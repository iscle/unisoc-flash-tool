/*
 * MUSB 2.0 HS bulk device driver for the Unisoc/Spreadtrum download agent.
 *
 * Polled (no interrupts). EP0 does minimal control/enumeration via PIO;
 * bulk EP5(IN)/EP6(OUT) move data through the Spreadtrum DMA linklist engine.
 * The controller presents the vendor interface (VID 0x1782 / PID 0x4D00) so
 * the host tool binds the same way it binds the stock loader.
 *
 * The BootROM powers the USB PHY/clock to download us, but the speed/state it
 * leaves the PHY in is not guaranteed; usb_init() calls usb_phy_init() (per-SoC)
 * to force a high-speed-ready UTMI PHY and then drives a host-visible
 * re-enumeration so the host binds the DA with its own descriptors.
 */
#include "usb.h"
#include "usb_regs.h"
#include "common.h"
#include "log.h"
#include "plat.h"       /* usb_phy_init() */
#include "cache.h"

/* enum_speed semantics match the BSP: 0 = High-Speed, 1 = Full-Speed. */
static int      s_fs;          /* 0 = HS (512), 1 = FS (64) */
static int      s_configured;
static int      s_rx_armed;
static uint32_t s_rx_max;

/* HW linklist nodes, 8-byte aligned. 16 bytes on these SoCs (the BSP's 12-byte
 * "DMA_V0" node is sp7731e only); the fourth word is reserved, zero. */
#define DMA_NODE_SIZE 16
static uint8_t  s_node_tx[DMA_NODE_SIZE] __attribute__((aligned(8)));
static uint8_t  s_node_rx[DMA_NODE_SIZE] __attribute__((aligned(8)));

/* ---- descriptors ---- */
static uint8_t dev_desc[18] = {
	0x12, 0x01, 0x00, 0x02, 0x00, 0x00, 0x00, 0x40,
	0x82, 0x17, 0x00, 0x4d, 0xff, 0xff, 0x00, 0x00,
	0x00, 0x01,
};

static uint8_t config_desc[32] = {
	/* configuration */
	0x09, 0x02, 0x20, 0x00, 0x01, 0x01, 0x00, 0xc0, 0x32,
	/* interface 0: vendor-specific, 2 endpoints */
	0x09, 0x04, 0x00, 0x00, 0x02, 0xff, 0x00, 0x00, 0x00,
	/* EP IN (0x85) bulk, wMaxPacketSize 512 */
	0x07, 0x05, 0x85, 0x02, 0x00, 0x02, 0x00,
	/* EP OUT (0x06) bulk, wMaxPacketSize 512 */
	0x07, 0x05, 0x06, 0x02, 0x00, 0x02, 0x00,
};

/* ---- helpers ---- */

static uint32_t maxp(void) { return s_fs ? USB_MAXP_FS : USB_MAXP_HS; }

static void ep0_write_fifo(const uint8_t *p, uint32_t n)
{
	while (n--)
		MUSB_B(MUSB_EP0_FIFO) = *p++;
}

static int ep0_wait_tx(void)
{
	int cnt = 100000;
	while (!(MUSB_H(MUSB_INTRTX) & BIT(0)) && --cnt)
		udelay(1);
	return cnt ? SUCCESS : ERROR;
}

static void ep0_get_descriptor(uint8_t desc_type, uint32_t wlength)
{
	const uint8_t *d = NULL;
	uint32_t len = 0;

	MUSB_B(MUSB_CSR0L) |= CSR0_SVC_RXPKTRDY;

	if (desc_type == 1) {               /* DEVICE */
		d = dev_desc;
		len = sizeof(dev_desc);
	} else if (desc_type == 2) {        /* CONFIGURATION */
		if (s_fs) {
			config_desc[22] = 0x40; config_desc[23] = 0x00;
			config_desc[29] = 0x40; config_desc[30] = 0x00;
		} else {
			config_desc[22] = 0x00; config_desc[23] = 0x02;
			config_desc[29] = 0x00; config_desc[30] = 0x02;
		}
		d = config_desc;
		len = sizeof(config_desc);
	} else {
		/* STRING/others not provided; ack with empty data. */
		MUSB_B(MUSB_CSR0L) |= (CSR0_TXPKTRDY | CSR0_DATAEND);
		return;
	}

	if (len > wlength)
		len = wlength;
	ep0_write_fifo(d, len);
	MUSB_B(MUSB_CSR0L) |= (CSR0_TXPKTRDY | CSR0_DATAEND);
}

static void configure_ep(void)
{
	uint32_t mp = maxp();

	MUSB_B(MUSB_INDEX) = USB_EP_IN;        /* 5 */
	MUSB_H(MUSB_INTRTXE) = 0x21;           /* EP0 + EP5 */
	MUSB_H(MUSB_INTRRXE) = 0x40;           /* EP6 */
	MUSB_B(MUSB_TX_FIFOS) = 0x17;
	MUSB_H(MUSB_TX_FIFOA) = 0x108;
	MUSB_H(MUSB_TXMAXP(USB_EP_IN)) = (uint16_t)mp;
	MUSB_B(MUSB_TXCSRL(USB_EP_IN)) = 0x48;
	MUSB_B(MUSB_TXCSRH(USB_EP_IN)) = 0x20;
	MUSB_B(MUSB_TXCSRH(USB_EP_IN)) |= (BIT(2) | BIT(4) | BIT(7));  /* ->0xB4 */

	MUSB_B(MUSB_INDEX) = USB_EP_OUT;       /* 6 */
	MUSB_B(MUSB_RX_FIFOS) = 0x17;
	MUSB_H(MUSB_RX_FIFOA) = 0x08;
	MUSB_H(MUSB_RXMAXP(USB_EP_OUT)) = (uint16_t)mp;
	MUSB_B(MUSB_RXCSRL(USB_EP_OUT)) = 0x90;
	MUSB_B(MUSB_RXCSRH(USB_EP_OUT)) |= (BIT(3) | BIT(5) | BIT(7));  /* 0xA8 */

	MUSB_B(MUSB_INDEX) = 0;
}

static void handle_setup(void)
{
	uint8_t s[8];
	int i;

	for (i = 0; i < 8; i++)
		s[i] = MUSB_B(MUSB_EP0_FIFO);

	/* INTRTX is read-to-clear and the SETUP packet itself has set the EP0
	 * bit. Drop it now, before DATAEND is written, so that ep0_wait_tx() waits
	 * for the status stage: FADDR must not change until that has completed. */
	(void)MUSB_H(MUSB_INTRTX);

	uint8_t  bmRequestType = s[0];
	uint8_t  bRequest = s[1];
	uint8_t  value_l = s[2];
	uint8_t  value_m = s[3];      /* descriptor type for GET_DESCRIPTOR */
	uint32_t wLength = (uint32_t)s[6] | ((uint32_t)s[7] << 8);
	uint8_t  type = (bmRequestType >> 5) & 0x3;   /* 0 std, 1 class, 2 vendor */

	if (type == 0) {              /* standard */
		switch (bRequest) {
		case 6:   /* GET_DESCRIPTOR */
			ep0_get_descriptor(value_m, wLength);
			break;
		case 5:   /* SET_ADDRESS */
			MUSB_B(MUSB_CSR0L) |= (CSR0_DATAEND | CSR0_SVC_RXPKTRDY);
			ep0_wait_tx();
			MUSB_B(MUSB_FADDR) = value_l;
			break;
		case 9:   /* SET_CONFIGURATION */
			MUSB_B(MUSB_CSR0L) |= (CSR0_DATAEND | CSR0_SVC_RXPKTRDY);
			ep0_wait_tx();
			configure_ep();
			s_rx_armed = 0;
			s_configured = 1;
			LOG("usb: configured (%s)\n", s_fs ? "FS" : "HS");
			break;
		case 0: { /* GET_STATUS */
			uint8_t st[2] = { 0, 0 };
			MUSB_B(MUSB_CSR0L) |= CSR0_SVC_RXPKTRDY;
			ep0_write_fifo(st, 2);
			MUSB_B(MUSB_CSR0L) |= (CSR0_TXPKTRDY | CSR0_DATAEND);
			break;
		}
		default:
			MUSB_B(MUSB_CSR0L) |= (CSR0_DATAEND | CSR0_SVC_RXPKTRDY);
			break;
		}
	} else {
		/* class/vendor: acknowledge the status stage, best effort */
		MUSB_B(MUSB_CSR0L) |= (CSR0_DATAEND | CSR0_SVC_RXPKTRDY);
		ep0_wait_tx();
	}
}

void usb_poll(void)
{
	uint8_t iu;

	MUSB_B(MUSB_INDEX) = 0;

	/* INTRUSB is read-to-clear. */
	iu = MUSB_B(MUSB_INTRUSB);
	if (iu & INTRUSB_RESET) {
		/* A USB bus reset reverts the device to address 0 (USB 2.0 §9.1.1);
		 * the host then re-assigns one via SET_ADDRESS. Clear FADDR in software
		 * so the forced re-enumeration (usb_init drops+re-asserts SOFTCONN)
		 * works even if this MUSB core does not auto-clear it on reset --
		 * otherwise the controller would keep the BootROM-assigned address,
		 * ignore address-0 traffic, and enumeration would hang. */
		MUSB_B(MUSB_FADDR) = 0;
		s_fs = (MUSB_B(MUSB_POWER) & POWER_HSMODE) ? 0 : 1;
		s_configured = 0;
		s_rx_armed = 0;
		LOG("usb: bus reset (%s)\n", s_fs ? "FS" : "HS");
	}

	if (MUSB_B(MUSB_CSR0L) & CSR0_RXPKTRDY)
		handle_setup();
}

int usb_init(void)
{
	s_fs = 0;
	s_configured = 0;
	s_rx_armed = 0;

	usb_phy_init();                      /* force HS-ready UTMI PHY (per-SoC) */
	mdelay(5);                           /* PHY settle, as BSP usb_startup() */

	/*
	 * Force a host-visible re-enumeration.
	 *
	 * The BootROM downloaded this payload with the device ALREADY enumerated
	 * and connected (its BSL descriptors live, D+ pullup asserted). Merely
	 * asserting SOFTCONN again is a no-op the host never sees, so it would keep
	 * the BootROM's endpoints and our vendor bulk EP5/EP6 (and thus HELLO)
	 * would never be reached. Explicitly drop the pullup (clear SOFTCONN) and
	 * hold it longer than the host's disconnect debounce, THEN assert it: the
	 * host sees an unplug followed by a fresh attach and enumerates the DA with
	 * its own descriptors.
	 */
	MUSB_B(MUSB_POWER) = POWER_HSENAB;   /* SOFTCONN cleared: signal disconnect */
	mdelay(150);                         /* > host unplug debounce */
	MUSB_B(MUSB_POWER) = POWER_INIT;     /* HS enable + soft-connect pullup */
	MUSB_B(MUSB_INTRUSBE) = 0xff;        /* enable all USB interrupts (polled) */
	LOG("usb: controller up, re-enumerated (disconnect+soft-connect)\n");
	return SUCCESS;
}

int usb_configured(void)
{
	return s_configured;
}

/* ---- DMA linklist node ---- */

static void build_node(uint8_t *node, const void *buf, uint32_t blk_len)
{
	memset(node, 0, DMA_NODE_SIZE);
	*(volatile uint32_t *)(node + 0) = (uint32_t)(uintptr_t)buf;
	/* frag_len is the USB packet fragment the DMA emits per transaction;
	 * it must equal the endpoint max packet (512 on HS) or the engine sends
	 * tiny packets -- 32 here throttled bulk to ~16 USB packets/KB and capped
	 * throughput near 0.85 MB/s. Track maxp() so FS (64) still works. */
	*(volatile uint16_t *)(node + 4) = (uint16_t)maxp();   /* frag_len */
	*(volatile uint16_t *)(node + 6) = (uint16_t)blk_len;  /* blk_len  */
	node[8] = 0x05;                                        /* ioc | list_end */
	dsb();
	dcache_clean(node, DMA_NODE_SIZE);   /* DMA engine reads the node from RAM */
}

int usb_send(const uint8_t *buf, uint32_t len)
{
	int cnt = 2000000;

	if (!s_configured)
		return ERROR;

	dcache_clean(buf, len);          /* commit payload for the TX DMA to read */
	build_node(s_node_tx, buf, len);
	MUSB_W(MUSB_DMA_CHN_INTR(USB_DMA_CH_TX)) |= DMA_INTR_EN_TX;
	MUSB_W(MUSB_DMA_CHN_LLIST_PTR(USB_DMA_CH_TX)) = (uint32_t)(uintptr_t)s_node_tx;
	MUSB_W(MUSB_DMA_CHN_CFG(USB_DMA_CH_TX)) |= DMA_CFG_EN;

	while (!(MUSB_W(MUSB_DMA_CHN_INTR(USB_DMA_CH_TX)) & DMA_INTR_LLIST_DONE)
	       && --cnt)
		udelay(1);

	MUSB_W(MUSB_DMA_CHN_INTR(USB_DMA_CH_TX)) |= DMA_INTR_CLR_TX;

	if (!cnt) {
		LOG("usb: tx timeout len=%u\n", len);
		return ERROR;
	}
	return (int)len;
}

static void rx_arm(uint8_t *buf, uint32_t maxlen)
{
	dcache_clean_inval(buf, maxlen);   /* clear stale lines before RX DMA fills it */
	build_node(s_node_rx, buf, maxlen);
	MUSB_W(MUSB_DMA_CHN_INTR(USB_DMA_CH_RX)) |= DMA_INTR_EN_RX;
	MUSB_W(MUSB_DMA_CHN_LLIST_PTR(USB_DMA_CH_RX)) = (uint32_t)(uintptr_t)s_node_rx;
	MUSB_W(MUSB_DMA_CHN_CFG(USB_DMA_CH_RX)) |= DMA_CFG_EN;
	s_rx_max = maxlen;
	s_rx_armed = 1;
}

int usb_recv(uint8_t *buf, uint32_t maxlen, uint32_t timeout_us)
{
	if (!s_configured) {
		usb_poll();
		return 0;
	}

	if (!s_rx_armed)
		rx_arm(buf, maxlen);

	while (timeout_us--) {
		usb_poll();
		if (MUSB_W(MUSB_DMA_CHN_INTR(USB_DMA_CH_RX)) & DMA_INTR_LLIST_DONE) {
			uint32_t residual =
				(MUSB_W(MUSB_DMA_CHN_LEN(USB_DMA_CH_RX)) >> 16) & 0xffff;
			uint32_t got = s_rx_max - residual;

			MUSB_W(MUSB_DMA_CHN_INTR(USB_DMA_CH_RX)) |= DMA_INTR_CLR_RX;
			s_rx_armed = 0;
			dsb();
			dcache_inval(buf, got);   /* CPU now reads the DMA'd request */
			return (int)got;
		}
		udelay(1);
	}
	return 0;   /* idle: still armed on the same buffer */
}

void usb_rx_reset(void)
{
	/* Stop the OUT channel and drop any partial transfer; next usb_recv
	 * re-arms a fresh one. */
	MUSB_W(MUSB_DMA_CHN_CFG(USB_DMA_CH_RX)) &= ~DMA_CFG_EN;
	MUSB_W(MUSB_DMA_CHN_INTR(USB_DMA_CH_RX)) |= DMA_INTR_CLR_RX;
	s_rx_armed = 0;
}
