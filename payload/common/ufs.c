/*
 * UFS driver for the Unisoc/Spreadtrum download agent.
 *
 * Portable UFSHCI 2.1 single-queue logic: controller enable, the UIC/DME link
 * startup, device init (NOP + fDeviceInit), Unit Descriptor read, and SCSI
 * TEST UNIT READY / READ(10) / WRITE(10) over a one-slot UTP transfer request
 * list. The SoC-specific M-PHY, clock, reset and regulator bring-up is NOT here
 * -- it is ufs_phy_init() in soc/<SOC>/plat.c, called once at the top of
 * ufs_init(), exactly as usb_init() calls usb_phy_init().
 *
 * NOT YET EXERCISED ON HARDWARE. The register sequence and descriptor layout
 * were reconstructed from the stock qogirl6 UFS SPL + FDL2 and cross-checked
 * against TF-A/U-Boot; it is carried as UNVERIFIED-ON-HARDWARE until a UFS unit
 * (DOOGEE Note56X Pro) confirms read AND write. There is no UART, so every
 * stage and every error is traced to the iRAM log ring (DUMP_LOG).
 *
 * DMA model. The controller is a bus master with 64-bit addressing (CAP b24),
 * so unlike the eMMC SDMA engine it reaches our iRAM .bss directly -- the
 * descriptors and command descriptor live in ordinary aligned .bss, not at a
 * pinned low address. UFS DMA is NOT cache-coherent with the CA53, so every
 * descriptor/buffer handed to the controller gets explicit cache maintenance
 * around the doorbell (clean before, invalidate after), the same contract the
 * eMMC and USB drivers follow.
 *
 * Single transfer slot only: task tag 1, doorbell bit 0, command type 1. The
 * HS-G2+ gear switch is deliberately deferred; the link runs at the default
 * low-speed gear established by the first DME_LINKSTARTUP.
 */
#include "ufs.h"
#include "ufs_regs.h"
#include "cache.h"
#include "common.h"
#include "config.h"
#include "plat.h"
#include "log.h"

#ifdef UFS_BASE_ADDR

#define UFS(off)  (UFS_BASE_ADDR + (off))

/* Poll budgets (microsecond / millisecond caps; never an unbounded spin). */
#define TMO_HCE_US       2000u      /* HCE ready after enable           */
#define TMO_UIC_MS       100u       /* one UIC command completion       */
#define TMO_LINK_MS      100u       /* device-present after linkstartup */
#define TMO_LIST_MS      100u       /* UTRL/UTMRL ready                 */
#define TMO_DBELL_US     10000000u  /* one transfer completion (~10 s)  */
#define NOP_RETRIES      2000u      /* NOP OUT retries while link settles */
#define FDEVINIT_POLLS   2000u      /* fDeviceInit clear poll           */

static ufs_info_t s_info;
static bool       s_ready;

/* DMA descriptors in our own cached iRAM .bss. Each is aligned to its UFSHCI
 * base requirement AND owns whole 64-byte cache lines so a neighbouring live
 * variable never shares an invalidated line:
 *   - the UTP transfer request list base must be 1024-byte aligned,
 *   - the command descriptor (UCD) base must be 128-byte aligned,
 *   - the UTP task-management list base must be 1024-byte aligned. */
static ufs_utrd_t  s_utrd  __attribute__((aligned(1024)));
static ufs_utmrd_t s_utmrd __attribute__((aligned(1024)));
static ufs_ucd_t   s_ucd   __attribute__((aligned(128)));

/* -------------------------------------------------- big-endian UPIU fields */

static void be16(uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)(v >> 8);
	p[1] = (uint8_t)v;
}

static void be32(uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v >> 24);
	p[1] = (uint8_t)(v >> 16);
	p[2] = (uint8_t)(v >> 8);
	p[3] = (uint8_t)v;
}

static uint64_t be64_rd(const uint8_t *p)
{
	uint64_t v = 0;
	int i;
	for (i = 0; i < 8; i++)
		v = (v << 8) | p[i];
	return v;
}

static uint32_t lo32(const void *p) { return (uint32_t)(uintptr_t)p; }
static uint32_t hi32(const void *p)
{
	return (uint32_t)((uint64_t)(uintptr_t)p >> 32);
}

/* ------------------------------------------------------------- UIC / DME */

/* Issue one UIC command and wait for its completion (IS.UCCS). Returns the
 * controller's result code (UCMDARG2 & 0xFF, 0 = success), or ERROR on a
 * completion timeout. */
static int uic_cmd(uint32_t cmd, uint32_t arg1, uint32_t arg2, uint32_t arg3)
{
	uint32_t cnt;

	/* The SPRD host needs a settle delay before every DME command
	 * (UFSHCD_QUIRK_DELAY_BEFORE_DME_CMDS in the mainline ufs-sprd driver);
	 * the controller can otherwise drop a command issued too soon after the
	 * previous one. We issue only a handful during init, so a flat ~1 ms each
	 * is free. */
	udelay(1000);

	writel(IS_UCCS, UFS(UFS_IS));        /* drop any stale completion */
	writel(arg1, UFS(UFS_UCMDARG1));
	writel(arg2, UFS(UFS_UCMDARG2));
	writel(arg3, UFS(UFS_UCMDARG3));
	writel(cmd, UFS(UFS_UICCMD));

	for (cnt = TMO_UIC_MS; cnt; cnt--) {
		if (readl(UFS(UFS_IS)) & IS_UCCS)
			break;
		mdelay(1);
	}
	if (!cnt) {
		LOG("ufs: uic cmd %02x no completion (is=%08x)\n",
		    cmd, readl(UFS(UFS_IS)));
		return ERROR;
	}
	writel(IS_UCCS, UFS(UFS_IS));        /* W1C ack */
	return (int)(readl(UFS(UFS_UCMDARG2)) & 0xffu);
}

static int dme_set(uint32_t attr, uint32_t val)
{
	int rc = uic_cmd(UIC_DME_SET, attr << 16, 0, val);
	if (rc != SUCCESS)
		LOG("ufs: DME_SET attr=%04x val=%x rc=%d\n", attr, val, rc);
	return rc;
}

/* ------------------------------------------------------ transfer submission */

/* Program the single UTRD slot, ring the doorbell, wait for completion and
 * return the Overall Command Status. `data`/`data_len` describe an optional
 * SCSI data buffer reached through the PRDT; descriptor reads pass data_len=0
 * (their data comes back in the command descriptor's response area). */
static int utp_exec(uint32_t dw0, uint16_t rsp_len_dw,
		    void *data, uint32_t data_len, bool is_write)
{
	uint16_t prdt_len = 0;
	uint32_t cnt;

	/* Build the PRDT for a data transfer (one entry per <= 256 KiB). */
	if (data_len) {
		uint32_t off = 0;

		while (off < data_len && prdt_len < ARRAY_SIZE(s_ucd.prdt)) {
			uint32_t chunk = data_len - off;
			uint8_t *p = (uint8_t *)data + off;

			if (chunk > PRD_MAX_BYTES)
				chunk = PRD_MAX_BYTES;
			s_ucd.prdt[prdt_len].base_lo = lo32(p);
			s_ucd.prdt[prdt_len].base_hi = hi32(p);
			s_ucd.prdt[prdt_len].rsvd    = 0;
			s_ucd.prdt[prdt_len].dbc     = chunk - 1u;
			off += chunk;
			prdt_len++;
		}
		if (off < data_len) {
			LOG("ufs: data %u too large for PRDT\n", data_len);
			return ERROR;
		}
	}

	/* Program the one transfer slot. */
	s_utrd.dw0      = dw0;
	s_utrd.dw1      = 0;
	s_utrd.ocs      = OCS_INVALID;
	s_utrd.dw3      = 0;
	s_utrd.ucd_lo   = lo32(&s_ucd);
	s_utrd.ucd_hi   = hi32(&s_ucd);
	s_utrd.rsp_len  = (uint16_t)rsp_len_dw;
	s_utrd.rsp_off  = (uint16_t)UTRD_RSP_OFF_DW;
	s_utrd.prdt_len = prdt_len;
	s_utrd.prdt_off = (uint16_t)UTRD_PRDT_OFF_DW;

	/* Hand the descriptor + command descriptor (and, for a write, the source
	 * data) to the controller: commit the CPU's writes to RAM first. A read
	 * buffer is clean+invalidated so no dirty line later evicts over the
	 * DMA'd data and no stale clean line shadows it. */
	dcache_clean_inval(&s_utrd, sizeof(s_utrd));
	dcache_clean_inval(&s_ucd, sizeof(s_ucd));
	if (data_len) {
		if (is_write)
			dcache_clean(data, data_len);
		else
			dcache_clean_inval(data, data_len);
	}
	dsb();

	/* Clear stale interrupt status, then ring the doorbell for slot 0. */
	writel(0xffffffffu, UFS(UFS_IS));
	writel(BIT(0), UFS(UFS_UTRLDBR));

	for (cnt = TMO_DBELL_US / 50u; cnt; cnt--) {
		uint32_t is = readl(UFS(UFS_IS));

		if (is)
			writel(is, UFS(UFS_IS));     /* W1C everything we saw */
		if (is & IS_FATAL) {
			LOG("ufs: fatal is=%08x uecpa=%08x uecdl=%08x\n", is,
			    readl(UFS(UFS_UECPA)), readl(UFS(UFS_UECDL)));
			writel(0xfffffffeu, UFS(UFS_UTRLCLR));  /* clear slot 0 */
			return ERROR;
		}
		if (!(readl(UFS(UFS_UTRLDBR)) & BIT(0)))
			break;                        /* slot retired: done */
		udelay(50);
	}
	if (!cnt) {
		LOG("ufs: doorbell timeout (dbr=%08x is=%08x)\n",
		    readl(UFS(UFS_UTRLDBR)), readl(UFS(UFS_IS)));
		writel(0xfffffffeu, UFS(UFS_UTRLCLR));
		return ERROR;
	}

	/* Completion: the controller has written OCS into the UTRD and the
	 * response UPIU (+ any read data) into RAM -- drop stale cache so the CPU
	 * reads what DMA wrote. */
	dsb();
	dcache_inval(&s_utrd, sizeof(s_utrd));
	dcache_inval(&s_ucd, sizeof(s_ucd));
	if (data_len && !is_write)
		dcache_inval(data, data_len);

	if ((s_utrd.ocs & OCS_MASK) != 0) {
		LOG("ufs: bad OCS=%x\n", s_utrd.ocs & OCS_MASK);
		return ERROR;
	}
	return SUCCESS;
}

/* Zero the request UPIU before each command so stale TSF bytes never leak. */
static void upiu_begin(uint8_t type, uint8_t lun)
{
	memset(&s_ucd.req, 0, sizeof(s_ucd.req));
	s_ucd.req.type = type;
	s_ucd.req.lun  = lun;
	s_ucd.req.tag  = 1;          /* single-slot driver: task tag always 1 */
}

/* ----------------------------------------------------------- device init */

static int ufs_nop(void)
{
	uint32_t i;

	for (i = 0; i < NOP_RETRIES; i++) {
		upiu_begin(UPIU_NOP_OUT, 0);
		if (utp_exec(UTRD_DW0_CMD, RSP_LEN_SHORT_DW, NULL, 0, false)
		    == SUCCESS && s_ucd.rsp.type == UPIU_NOP_IN)
			return SUCCESS;
		mdelay(1);
	}
	LOG("ufs: NOP never answered (last rsp type=%02x)\n", s_ucd.rsp.type);
	return ERROR;
}

static int ufs_query_flag(uint8_t func, uint8_t opcode, uint8_t idn)
{
	upiu_begin(UPIU_QUERY_REQ, 0);
	s_ucd.req.function = func;
	s_ucd.req.tsf[0]   = opcode;
	s_ucd.req.tsf[1]   = idn;
	if (utp_exec(UTRD_DW0_CMD, RSP_LEN_SHORT_DW, NULL, 0, false) != SUCCESS)
		return ERROR;
	if (s_ucd.rsp.type != UPIU_QUERY_RESP) {
		LOG("ufs: query op=%02x bad rsp type=%02x\n", opcode,
		    s_ucd.rsp.type);
		return ERROR;
	}
	return SUCCESS;
}

/* Set fDeviceInit, then poll it until the device clears it (init complete). */
static int ufs_device_init(void)
{
	uint32_t i;

	if (ufs_query_flag(QUERY_FUNC_WRITE, QUERY_OP_SET_FLAG,
			   FLAG_IDN_DEVICE_INIT) != SUCCESS) {
		LOG("ufs: SET_FLAG fDeviceInit failed\n");
		return ERROR;
	}

	for (i = 0; i < FDEVINIT_POLLS; i++) {
		if (ufs_query_flag(QUERY_FUNC_READ, QUERY_OP_READ_FLAG,
				   FLAG_IDN_DEVICE_INIT) != SUCCESS)
			return ERROR;
		if (((uint8_t *)&s_ucd.rsp)[QUERY_RESP_FLAG_BYTE] == 0) {
			LOG("ufs: fDeviceInit cleared (poll %u)\n", i);
			return SUCCESS;
		}
		mdelay(1);
	}
	LOG("ufs: fDeviceInit never cleared\n");
	return ERROR;
}

/* Read LU `lun`'s Unit Descriptor and record its block size + count. */
static int ufs_read_unit_desc(uint8_t lun)
{
	const uint8_t *d = s_ucd.data;
	uint8_t blksz_log;

	upiu_begin(UPIU_QUERY_REQ, 0);
	s_ucd.req.function = QUERY_FUNC_READ;
	s_ucd.req.tsf[0]   = QUERY_OP_READ_DESC;
	s_ucd.req.tsf[1]   = DESC_IDN_UNIT;
	s_ucd.req.tsf[2]   = lun;                 /* INDEX = LU number */
	s_ucd.req.tsf[7]   = 0xff;                /* requested length (be16 low) */
	if (utp_exec(UTRD_DW0_CMD, RSP_LEN_DESC_DW, NULL, 0, false) != SUCCESS)
		return ERROR;
	if (s_ucd.rsp.type != UPIU_QUERY_RESP) {
		LOG("ufs: unit-desc bad rsp type=%02x\n", s_ucd.rsp.type);
		return ERROR;
	}

	blksz_log = d[UD_LOGICAL_BLK_SIZE];
	if (blksz_log < 9 || blksz_log > 16) {    /* 512 B .. 64 KiB sanity */
		LOG("ufs: implausible bLogicalBlockSize=%u\n", blksz_log);
		return ERROR;
	}
	s_info.block_size  = 1u << blksz_log;
	s_info.block_count = (uint32_t)be64_rd(&d[UD_LOGICAL_BLK_COUNT]);
	return SUCCESS;
}

/* ---------------------------------------------------------------- SCSI */

static int scsi_tur(uint8_t lun)
{
	upiu_begin(UPIU_COMMAND, lun);
	s_ucd.req.tsf[4] = SCSI_TEST_UNIT_READY;  /* CDB[0]; rest zero */
	if (utp_exec(UTRD_DW0_CMD, RSP_LEN_SCSI_DW, NULL, 0, false) != SUCCESS)
		return ERROR;
	if (s_ucd.rsp.type != UPIU_RESPONSE ||
	    s_ucd.rsp.response != 0 || s_ucd.rsp.status != 0) {
		LOG("ufs: TUR rsp type=%02x resp=%02x status=%02x\n",
		    s_ucd.rsp.type, s_ucd.rsp.response, s_ucd.rsp.status);
		return ERROR;
	}
	return SUCCESS;
}

static int scsi_rw10(uint8_t lun, uint32_t lba, uint32_t count,
		     void *buf, bool is_write)
{
	uint8_t *cdb = &s_ucd.req.tsf[4];
	uint32_t bytes = count * s_info.block_size;

	upiu_begin(UPIU_COMMAND, lun);
	s_ucd.req.flags = is_write ? UPIU_FLAG_WRITE : UPIU_FLAG_READ;
	be32(&s_ucd.req.tsf[0], bytes);           /* expected transfer length */
	cdb[0] = is_write ? SCSI_WRITE10 : SCSI_READ10;
	cdb[1] = 0;                               /* FDL2 clears FUA */
	be32(&cdb[2], lba);
	be16(&cdb[7], (uint16_t)count);

	if (utp_exec(is_write ? UTRD_DW0_WRITE : UTRD_DW0_READ,
		     RSP_LEN_SCSI_DW, buf, bytes, is_write) != SUCCESS)
		return ERROR;
	if (s_ucd.rsp.type != UPIU_RESPONSE ||
	    s_ucd.rsp.response != 0 || s_ucd.rsp.status != 0) {
		LOG("ufs: %s lba=%u rsp type=%02x resp=%02x status=%02x\n",
		    is_write ? "WRITE" : "READ", lba, s_ucd.rsp.type,
		    s_ucd.rsp.response, s_ucd.rsp.status);
		return ERROR;
	}
	return SUCCESS;
}

/* ---------------------------------------------------------------- init */

int ufs_init(void)
{
	uint32_t cnt;

	s_ready = false;
	memset(&s_info, 0, sizeof(s_info));
	memset(&s_utrd, 0, sizeof(s_utrd));
	memset(&s_utmrd, 0, sizeof(s_utmrd));
	memset(&s_ucd, 0, sizeof(s_ucd));

	LOG("ufs: init begin base=%p\n", (void *)(uintptr_t)UFS_BASE_ADDR);

	/* SoC M-PHY + clocks + regulators (per-SoC, like usb_phy_init). */
	ufs_phy_init();

	/* Controller reset: HCE 0 -> 1, wait until it reads back enabled. */
	writel(0, UFS(UFS_HCE));
	udelay(1000);
	writel(HCE_ENABLE, UFS(UFS_HCE));
	for (cnt = TMO_HCE_US; cnt; cnt--) {
		if (readl(UFS(UFS_HCE)) & HCE_ENABLE)
			break;
		udelay(1);
	}
	if (!cnt) {
		LOG("ufs: HCE never enabled\n");
		return ERROR;
	}
	LOG("ufs: HCE up, cap=%08x ver=%08x\n",
	    readl(UFS(UFS_CAP)), readl(UFS(UFS_VER)));

	/* Wait for the UIC command interface to be ready before the DME sets. */
	for (cnt = TMO_LINK_MS; cnt; cnt--) {
		if (readl(UFS(UFS_HCS)) & HCS_UCRDY)
			break;
		mdelay(1);
	}
	if (!cnt)
		LOG("ufs: UCRDY not set (hcs=%08x), trying anyway\n",
		    readl(UFS(UFS_HCS)));

	/* Pre-link DME programming (qogirl6 SPL: these two attributes only). */
	dme_set(PA_LOCAL_TX_LCC_ENABLE, 0);
	dme_set(VS_DEBUG_SAVE_CONFIG_TIME, 0x13);

	/* Link startup at the default gear (no HS switch here). */
	if (uic_cmd(UIC_DME_LINKSTARTUP, 0, 0, 0) != SUCCESS) {
		LOG("ufs: DME_LINKSTARTUP failed\n");
		return ERROR;
	}
	for (cnt = TMO_LINK_MS; cnt; cnt--) {
		if (readl(UFS(UFS_HCS)) & HCS_DP)
			break;
		mdelay(1);
	}
	if (!cnt) {
		LOG("ufs: no device present after linkstartup (hcs=%08x)\n",
		    readl(UFS(UFS_HCS)));
		return ERROR;
	}
	LOG("ufs: link up (hcs=%08x)\n", readl(UFS(UFS_HCS)));

	/* Program the one-slot transfer list and the (unused but required) task
	 * management list, then start both and wait until they report ready. */
	s_utmrd.ocs = OCS_INVALID;
	writel(lo32(&s_utrd), UFS(UFS_UTRLBA));
	writel(hi32(&s_utrd), UFS(UFS_UTRLBAU));
	writel(lo32(&s_utmrd), UFS(UFS_UTMRLBA));
	writel(hi32(&s_utmrd), UFS(UFS_UTMRLBAU));
	dcache_clean_inval(&s_utrd, sizeof(s_utrd));
	dcache_clean_inval(&s_utmrd, sizeof(s_utmrd));
	dsb();
	writel(BIT(0), UFS(UFS_UTRLRSR));
	writel(BIT(0), UFS(UFS_UTMRLRSR));
	for (cnt = TMO_LIST_MS; cnt; cnt--) {
		if ((readl(UFS(UFS_HCS)) & (HCS_UTRLRDY | HCS_UTMRLRDY)) ==
		    (HCS_UTRLRDY | HCS_UTMRLRDY))
			break;
		mdelay(1);
	}
	if (!cnt) {
		LOG("ufs: lists not ready (hcs=%08x)\n", readl(UFS(UFS_HCS)));
		return ERROR;
	}

	/* Device init: NOP handshake, then fDeviceInit. */
	if (ufs_nop() != SUCCESS)
		return ERROR;
	LOG("ufs: NOP ok\n");
	if (ufs_device_init() != SUCCESS)
		return ERROR;

	/* Identify LU0 and confirm it is ready. */
	if (ufs_read_unit_desc(0) != SUCCESS)
		return ERROR;
	LOG("ufs: LU0 block_size=%u block_count=%u\n",
	    s_info.block_size, s_info.block_count);
	if (scsi_tur(0) != SUCCESS) {
		LOG("ufs: LU0 not ready\n");
		return ERROR;
	}

	s_ready = true;
	LOG("ufs: ready, %u blocks x %u B (%u MiB)\n", s_info.block_count,
	    s_info.block_size,
	    (uint32_t)(((uint64_t)s_info.block_count * s_info.block_size) >> 20));
	return SUCCESS;
}

const ufs_info_t *ufs_get_info(void)
{
	return s_ready ? &s_info : NULL;
}

int ufs_read(uint32_t lun, uint32_t lba, uint32_t count, uint8_t *buf)
{
	if (!s_ready || count == 0)
		return ERROR;
	return scsi_rw10((uint8_t)lun, lba, count, buf, false);
}

int ufs_write(uint32_t lun, uint32_t lba, uint32_t count, const uint8_t *buf)
{
	if (!s_ready || count == 0)
		return ERROR;
	return scsi_rw10((uint8_t)lun, lba, count, (void *)buf, true);
}

#else  /* !UFS_BASE_ADDR: this SoC has no UFS controller */

int ufs_init(void) { return ERROR; }
const ufs_info_t *ufs_get_info(void) { return NULL; }

int ufs_read(uint32_t lun, uint32_t lba, uint32_t count, uint8_t *buf)
{
	(void)lun; (void)lba; (void)count; (void)buf;
	return ERROR;
}

int ufs_write(uint32_t lun, uint32_t lba, uint32_t count, const uint8_t *buf)
{
	(void)lun; (void)lba; (void)count; (void)buf;
	return ERROR;
}

#endif /* UFS_BASE_ADDR */
