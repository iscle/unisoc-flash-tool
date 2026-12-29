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
 * HARDWARE STATUS. Test #1 on the DOOGEE Note56X Pro proved the M-PHY replay
 * and DME link startup bring the link UP (HCS device-present, UIC/DME all
 * ready). BUT with the descriptors in ordinary cached .bss the controller
 * never wrote completion back: OCS stayed at its 0x0f seed and the response
 * UPIU stayed all-zero even though the doorbell cleared. Two candidate causes:
 * the CPU D-cache shadowing the controller's writeback, and the descriptor
 * region not being where the UFS master actually completes. This revision
 * removes BOTH as variables in a single on-hardware pass:
 *
 *   - DESCRIPTOR memory is UNCACHED. The descriptor lists (UTRD/UTMRD) and the
 *     command descriptor (UCD) live in a dedicated window
 *     [UFS_DMA_BASE, UFS_DMA_BASE+UFS_DMA_SIZE) that mmu.c maps Normal
 *     Non-Cacheable. The controller's writeback is therefore always visible to
 *     the CPU with no cache maintenance, and -- unlike Device memory -- the CPU
 *     may still use ordinary byte/unaligned access patterns on it. (The BULK
 *     DATA bounce s_data is the exception: when UFS_DATA_CACHED it is a CACHED
 *     buffer with explicit cache maintenance in scsi_rw10, because the CPU copy
 *     out of uncached iRAM at ~3 MB/s was the throughput bottleneck. No
 *     completion status is read from s_data, so only CPU-side speed changes.)
 *
 *   - The descriptor base is SWEPT, not hardcoded. ufs_init() probes several
 *     page-aligned bases across the window (all above the DA image and inside
 *     the MMU-mapped 2 MiB iRAM block) and adopts the first one the controller
 *     actually completes a NOP into (OCS leaves its seed or a response UPIU
 *     appears). Each probe logs the post-doorbell UTRLDBR readback so a run
 *     that still fails tells us whether the doorbell even armed.
 *
 * There is no UART, so every stage and every error is traced to the iRAM log
 * ring (DUMP_LOG). It is carried as UNVERIFIED-ON-HARDWARE until a UFS unit
 * confirms read AND write.
 *
 * Single transfer slot only: task tag 1, doorbell bit 0, command type 1.
 *
 * After device init the link is raised from the default low-speed (PWM-G1) mode
 * left by DME_LINKSTARTUP to HS-G3 (2 lanes, rate B) via a UniPro power-mode
 * change (ufs_switch_hs). That step is strictly best-effort: any failure logs
 * and leaves the proven low-speed link in place, so I/O always works.
 */
#include "ufs.h"
#include "ufs_regs.h"
#include "common.h"
#include "config.h"
#include "cache.h"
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
#define NOP_RETRIES      8u         /* NOP OUT retries (small: keep the 4 KiB
				     * log ring from evicting the link lines) */
#define FDEVINIT_POLLS   2000u      /* fDeviceInit clear poll           */
#define UA_RETRIES       5u         /* CHECK-CONDITION / UNIT-ATTENTION drains */
#define TMO_PWRMODE_MS   100u       /* HS power-mode-change completion   */

/* Default the data-cache toggle off if the SoC did not opt in (keeps the
 * proven uncached in-arena bounce for any future UFS SoC that has not vetted
 * cached-DMA coherency for the UFS master). ums9230 defines it = 1 in soc.h. */
#ifndef UFS_DATA_CACHED
#define UFS_DATA_CACHED  0
#endif

/* Layout of one candidate arena inside the uncached DMA window. UTRD at the
 * base (1024-byte aligned since every candidate is page aligned), UCD at
 * +0x400 (128-byte aligned, 0x480 long so it ends at +0x880) and an 18-byte
 * REQUEST SENSE buffer at +0x900 (its own slot so a sense fetch during a retry
 * never clobbers staged write data). The bulk SCSI data bounce (s_data) is
 * DA_EMMC_STAGE bytes (8 KiB) -- one proto staging transfer, not a whole chunk:
 * do_read/do_write loop over the chunk in staging units. When UFS_DATA_CACHED
 * it lives in CACHED iRAM at DA_UFS_DATA_ADDR (fast CPU copy/CRC; the per-byte
 * copy out of uncached iRAM at ~3 MB/s was the throughput bottleneck); when 0 it
 * sits at arena +0x1000, uncached like the descriptors. The UTMRD (task-mgmt
 * list, required but unused) sits alone in the window's top page. */
#define UFS_UCD_OFF      0x400u
#define UFS_SENSE_OFF    0x900u
#define UFS_DATA_OFF     0x1000u
#define UFS_DATA_BYTES   DA_EMMC_STAGE                      /* 8 KiB bounce (one stage) */
#define UFS_UTMRD_ADDR   (UFS_DMA_BASE + UFS_DMA_SIZE - 0x1000u)

/* Reachability-sweep candidate descriptor bases. Test #1's cached descriptors
 * never got a writeback; these probe uncached SRAM offsets and the first the
 * controller completes a NOP into wins (test #2: the lowest, 0x65012000, works
 * -- it was cache, not reachability). Candidate 0 (0x65012000) is adopted on
 * this unit and the sweep breaks on the first success. In the UNCACHED-bounce
 * build a second candidate (0x65013000) is a fallback; in the CACHED build that
 * page IS the fixed data bounce (DA_UFS_DATA_ADDR = 0x65013000), so it is
 * excluded -- probing it would run cached descriptors with no maintenance and,
 * if adopted, collide with the bounce. */
static const uint32_t s_cand[] = {
	UFS_DMA_BASE + 0x0000u,   /* at the DA ceiling (adopted on test #2) */
#if !UFS_DATA_CACHED
	UFS_DMA_BASE + 0x1000u,   /* by the vendor SPL's 0x65011800 spot    */
#endif
};

/* Build-time layout guards for the hand-packed DMA window + the cached data
 * bounce + the parked staging buffer: the descriptor arena, the UTMRD, the data
 * bounce and dmabuf must neither overlap nor overrun the proven-backed 64 KiB
 * iRAM region above the image. iobuf is NOT here -- it lives in low .bss (USB
 * DMA cannot reach the high window), bounded by DA_IRAM_HARD_CEIL. */
_Static_assert(UFS_UTMRD_ADDR + 0x1000u <= UFS_DMA_BASE + UFS_DMA_SIZE,
	       "UTMRD page falls outside the DMA window");
#if UFS_DATA_CACHED
/* The cached bounce is a WB slice carved inside the NC window at the page right
 * after the descriptor arena -- exactly where PR #1's hardware-proven uncached
 * bounce sat, so the controller provably reaches it (mmu.c maps these pages WB;
 * the DMA sees physical SRAM regardless). */
_Static_assert(DA_UFS_DATA_ADDR == UFS_DMA_BASE + UFS_DATA_OFF,
	       "cached UFS data bounce must follow the descriptor page");
_Static_assert((DA_UFS_DATA_ADDR & 0xfffu) == 0u && (UFS_DATA_BYTES & 0xfffu) == 0u,
	       "cached UFS data bounce must occupy whole 4 KiB pages");
_Static_assert(DA_UFS_DATA_ADDR + UFS_DATA_BYTES <= UFS_UTMRD_ADDR,
	       "cached UFS data bounce overruns the UTMRD page");
#else
_Static_assert((UFS_DMA_BASE + 0x1000u) + UFS_DATA_OFF + UFS_DATA_BYTES
		       <= UFS_UTMRD_ADDR,
	       "top candidate arena overruns the UTMRD page");
#endif
#ifdef DA_DMABUF_ADDR
_Static_assert(UFS_DMA_BASE + UFS_DMA_SIZE <= DA_DMABUF_ADDR,
	       "uncached DMA window overlaps the parked staging buffer");
_Static_assert(DA_DMABUF_ADDR + DA_EMMC_STAGE <= UFS_DMA_BASE + 0x10000u,
	       "parked staging buffer overruns the 64 KiB iRAM safe top");
#endif

static ufs_info_t s_info;
static bool       s_ready;
/* Sticky: set once an HS switch is left uncertain, so this and every later
 * init re-establish and keep the proven PWM-G1 link instead of retrying HS. */
static bool       s_hs_disabled;

/* Live pointers. s_utrd/s_ucd/s_sense follow the adopted (or currently-probed)
 * base and the UTMRD is fixed -- all in the uncached window, so no cache
 * maintenance is ever done on them (the mapping is Non-Cacheable). s_data (the
 * bulk SCSI bounce) is the exception: when UFS_DATA_CACHED it is a fixed CACHED
 * buffer and scsi_rw10 does explicit cache maintenance around every transfer;
 * when 0 it is base-relative in the uncached arena like the rest. */
static volatile ufs_utrd_t  *s_utrd;
static volatile ufs_ucd_t   *s_ucd;
static volatile uint8_t     *s_data;
static volatile uint8_t     *s_sense;
static volatile ufs_utmrd_t *s_utmrd;

/* UTRLDBR read back immediately after the doorbell write -- the single most
 * diagnostic value: if it is 0 the slot never armed; if it is 1 and later
 * clears with no writeback the completion DMA is landing elsewhere. */
static uint32_t s_last_dbr;

/* -------------------------------------------------- big-endian UPIU fields */

static void be16(volatile uint8_t *p, uint16_t v)
{
	p[0] = (uint8_t)(v >> 8);
	p[1] = (uint8_t)v;
}

static void be32(volatile uint8_t *p, uint32_t v)
{
	p[0] = (uint8_t)(v >> 24);
	p[1] = (uint8_t)(v >> 16);
	p[2] = (uint8_t)(v >> 8);
	p[3] = (uint8_t)v;
}

static uint64_t be64_rd(const volatile uint8_t *p)
{
	uint64_t v = 0;
	int i;
	for (i = 0; i < 8; i++)
		v = (v << 8) | p[i];
	return v;
}

static uint32_t lo32(const volatile void *p)
{
	return (uint32_t)(uintptr_t)p;
}
static uint32_t hi32(const volatile void *p)
{
	return (uint32_t)((uint64_t)(uintptr_t)p >> 32);
}

/* Point the live descriptor pointers at a candidate arena base. The bulk data
 * bounce s_data is bound here only in the uncached-arena mode; when
 * UFS_DATA_CACHED it is a fixed cached buffer set once in ufs_init. */
static void bind_base(uint32_t base)
{
	s_utrd  = (volatile ufs_utrd_t *)(uintptr_t)base;
	s_ucd   = (volatile ufs_ucd_t  *)(uintptr_t)(base + UFS_UCD_OFF);
	s_sense = (volatile uint8_t    *)(uintptr_t)(base + UFS_SENSE_OFF);
#if !UFS_DATA_CACHED
	s_data  = (volatile uint8_t    *)(uintptr_t)(base + UFS_DATA_OFF);
#endif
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

/* DME_GET: the read-back attribute value lands in UCMDARG3. */
static int dme_get(uint32_t attr, uint32_t *val)
{
	int rc = uic_cmd(UIC_DME_GET, attr << 16, 0, 0);
	if (rc != SUCCESS) {
		LOG("ufs: DME_GET attr=%04x rc=%d\n", attr, rc);
		return ERROR;
	}
	*val = readl(UFS(UFS_UCMDARG3));
	return SUCCESS;
}

/* DME_PEER_GET: read an attribute from the *device* side of the link (used to
 * learn the peer's max HS gear before a power-mode change). Same ARG3 result. */
static int dme_peer_get(uint32_t attr, uint32_t *val)
{
	int rc = uic_cmd(UIC_DME_PEER_GET, attr << 16, 0, 0);
	if (rc != SUCCESS) {
		LOG("ufs: DME_PEER_GET attr=%04x rc=%d\n", attr, rc);
		return ERROR;
	}
	*val = readl(UFS(UFS_UCMDARG3));
	return SUCCESS;
}

/* ------------------------------------------------------ transfer submission */

/* Program the single UTRD slot, ring the doorbell, wait for completion and
 * return the Overall Command Status. `data`/`data_len` describe an optional
 * SCSI data buffer reached through the PRDT; descriptor reads pass data_len=0
 * (their data comes back in the command descriptor's response area).
 *
 * The descriptors are Non-Cacheable, so there is no clean/invalidate here --
 * only dsb() barriers to order the descriptor writes before the MMIO doorbell
 * and the completion reads after the doorbell clears. Any cache maintenance for
 * a cached `data` buffer is the caller's responsibility (scsi_rw10 brackets the
 * call), and the dsb() in dcache_*()/here orders it against the doorbell. */
static int utp_exec(uint32_t dw0, uint16_t rsp_len_dw,
		    volatile void *data, uint32_t data_len)
{
	uint16_t prdt_len = 0;
	uint32_t cnt;

	/* Build the PRDT for a data transfer (one entry per <= 256 KiB). */
	if (data_len) {
		uint32_t off = 0;

		while (off < data_len && prdt_len < ARRAY_SIZE(s_ucd->prdt)) {
			uint32_t chunk = data_len - off;
			volatile uint8_t *p = (volatile uint8_t *)data + off;

			if (chunk > PRD_MAX_BYTES)
				chunk = PRD_MAX_BYTES;
			s_ucd->prdt[prdt_len].base_lo = lo32(p);
			s_ucd->prdt[prdt_len].base_hi = hi32(p);
			s_ucd->prdt[prdt_len].rsvd    = 0;
			s_ucd->prdt[prdt_len].dbc     = chunk - 1u;
			off += chunk;
			prdt_len++;
		}
		if (off < data_len) {
			LOG("ufs: data %u too large for PRDT\n", data_len);
			return ERROR;
		}
	}

	/* Program the one transfer slot. */
	s_utrd->dw0      = dw0;
	s_utrd->dw1      = 0;
	s_utrd->ocs      = OCS_INVALID;
	s_utrd->dw3      = 0;
	s_utrd->ucd_lo   = lo32(s_ucd);
	s_utrd->ucd_hi   = hi32(s_ucd);
	s_utrd->rsp_len  = (uint16_t)rsp_len_dw;
	s_utrd->rsp_off  = (uint16_t)UTRD_RSP_OFF_DW;
	s_utrd->prdt_len = prdt_len;
	s_utrd->prdt_off = (uint16_t)UTRD_PRDT_OFF_DW;

	/* Commit the Non-Cacheable descriptor writes before the doorbell. */
	dsb();

	/* Clear stale interrupt status, then ring the doorbell for slot 0 and
	 * immediately read the doorbell back (instrumentation: proves whether the
	 * controller accepted the slot at all). */
	writel(0xffffffffu, UFS(UFS_IS));
	writel(BIT(0), UFS(UFS_UTRLDBR));
	s_last_dbr = readl(UFS(UFS_UTRLDBR));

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

	/* Completion: order the reads of the Non-Cacheable writeback after the
	 * doorbell-clear we just observed. */
	dsb();

	if ((s_utrd->ocs & OCS_MASK) != 0) {
		LOG("ufs: bad OCS=%x\n", s_utrd->ocs & OCS_MASK);
		return ERROR;
	}
	return SUCCESS;
}

/* Zero the request UPIU before each command so stale TSF bytes never leak. */
static void upiu_begin(uint8_t type, uint8_t lun)
{
	memset((void *)&s_ucd->req, 0, sizeof(s_ucd->req));
	s_ucd->req.type = type;
	s_ucd->req.lun  = lun;
	s_ucd->req.tag  = 1;          /* single-slot driver: task tag always 1 */
}

/* ----------------------------------------------------------- device init */

static int ufs_nop(void)
{
	uint32_t i;

	for (i = 0; i < NOP_RETRIES; i++) {
		upiu_begin(UPIU_NOP_OUT, 0);
		(void)utp_exec(UTRD_DW0_CMD, RSP_LEN_SHORT_DW, NULL, 0);
		LOG("ufs: nop[%u] dbr_rb=%08x ocs=%x rsp=%02x\n", i, s_last_dbr,
		    s_utrd->ocs & OCS_MASK, s_ucd->rsp.type);
		if ((s_utrd->ocs & OCS_MASK) == 0 &&
		    s_ucd->rsp.type == UPIU_NOP_IN)
			return SUCCESS;
		mdelay(1);
	}
	LOG("ufs: NOP never answered\n");
	return ERROR;
}

static int ufs_query_flag(uint8_t func, uint8_t opcode, uint8_t idn)
{
	upiu_begin(UPIU_QUERY_REQ, 0);
	s_ucd->req.function = func;
	s_ucd->req.tsf[0]   = opcode;
	s_ucd->req.tsf[1]   = idn;
	if (utp_exec(UTRD_DW0_CMD, RSP_LEN_SHORT_DW, NULL, 0) != SUCCESS)
		return ERROR;
	if (s_ucd->rsp.type != UPIU_QUERY_RESP) {
		LOG("ufs: query op=%02x bad rsp type=%02x\n", opcode,
		    s_ucd->rsp.type);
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
		if (((volatile uint8_t *)&s_ucd->rsp)[QUERY_RESP_FLAG_BYTE] == 0) {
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
	const volatile uint8_t *d = s_ucd->data;
	uint8_t blksz_log;

	upiu_begin(UPIU_QUERY_REQ, 0);
	s_ucd->req.function = QUERY_FUNC_READ;
	s_ucd->req.tsf[0]   = QUERY_OP_READ_DESC;
	s_ucd->req.tsf[1]   = DESC_IDN_UNIT;
	s_ucd->req.tsf[2]   = lun;                 /* INDEX = LU number */
	s_ucd->req.tsf[7]   = 0xff;                /* requested length (be16 low) */
	if (utp_exec(UTRD_DW0_CMD, RSP_LEN_DESC_DW, NULL, 0) != SUCCESS)
		return ERROR;
	if (s_ucd->rsp.type != UPIU_QUERY_RESP) {
		LOG("ufs: unit-desc bad rsp type=%02x\n", s_ucd->rsp.type);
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

/* REQUEST SENSE(6): read the pending sense data -- which also drains/clears a
 * CHECK CONDITION such as the power-on UNIT ATTENTION -- into the dedicated
 * sense slot, and log the sense key / ASC / ASCQ. Best-effort: a transport
 * failure is logged but left for the caller's retry budget to handle. The
 * sense slot is separate from the data bounce, so draining a UA mid-retry
 * never disturbs a staged WRITE payload. */
static void scsi_request_sense(uint8_t lun)
{
	volatile uint8_t *cdb;

	upiu_begin(UPIU_COMMAND, lun);
	s_ucd->req.flags = UPIU_FLAG_READ;
	be32(&s_ucd->req.tsf[0], REQ_SENSE_LEN);   /* expected data-in length */
	cdb = &s_ucd->req.tsf[4];
	cdb[0] = SCSI_REQUEST_SENSE;
	cdb[4] = REQ_SENSE_LEN;                    /* allocation length */
	if (utp_exec(UTRD_DW0_READ, RSP_LEN_SCSI_DW, s_sense, REQ_SENSE_LEN)
	    != SUCCESS) {
		LOG("ufs: REQUEST SENSE transport failed\n");
		return;
	}
	LOG("ufs: sense key=%02x asc=%02x ascq=%02x (status=%02x)\n",
	    s_sense[SENSE_KEY_OFF] & 0x0fu, s_sense[SENSE_ASC_OFF],
	    s_sense[SENSE_ASCQ_OFF], s_ucd->rsp.status);
}

/* Classify the Command-Response UPIU left in s_ucd->rsp after a SCSI command:
 *   0  GOOD           (Target Success + SCSI status GOOD)
 *   1  CHECK CONDITION (retryable after a REQUEST SENSE drains the sense)
 *  -1  any other response (hard error). In a UFS Response UPIU the Response
 *      byte is +6 and the SCSI Status byte is +7. */
static int scsi_rsp_class(void)
{
	if (s_ucd->rsp.type != UPIU_RESPONSE)
		return -1;
	if (s_ucd->rsp.response == 0 && s_ucd->rsp.status == SCSI_STAT_GOOD)
		return 0;
	if (s_ucd->rsp.status == SCSI_STAT_CHECK_COND)
		return 1;
	return -1;
}

static int scsi_tur(uint8_t lun)
{
	uint32_t i;

	/* The first command after power-on/HCE-reset/link-startup draws a
	 * UNIT ATTENTION (CHECK CONDITION); drain it with REQUEST SENSE and
	 * retry until the LU reports GOOD. */
	for (i = 0; i < UA_RETRIES; i++) {
		int cls;

		upiu_begin(UPIU_COMMAND, lun);
		s_ucd->req.tsf[4] = SCSI_TEST_UNIT_READY;  /* CDB[0]; rest zero */
		if (utp_exec(UTRD_DW0_CMD, RSP_LEN_SCSI_DW, NULL, 0) != SUCCESS)
			return ERROR;

		cls = scsi_rsp_class();
		if (cls == 0)
			return SUCCESS;
		if (cls != 1) {
			LOG("ufs: TUR rsp type=%02x resp=%02x status=%02x\n",
			    s_ucd->rsp.type, s_ucd->rsp.response,
			    s_ucd->rsp.status);
			return ERROR;
		}
		LOG("ufs: TUR check-cond (resp=%02x) -> request sense\n",
		    s_ucd->rsp.response);
		scsi_request_sense(lun);                   /* drains the UA */
		mdelay(10);
	}
	LOG("ufs: TUR still check-cond after %u drains\n", UA_RETRIES);
	return ERROR;
}

static int scsi_rw10(uint8_t lun, uint32_t lba, uint32_t count,
		     uint8_t *buf, bool is_write)
{
	uint32_t bytes = count * s_info.block_size;
	uint32_t i;

	if (bytes > UFS_DATA_BYTES) {
		LOG("ufs: rw bytes=%u exceeds bounce %u\n", bytes,
		    (uint32_t)UFS_DATA_BYTES);
		return ERROR;
	}

	/* Stage write data through the bounce once, before the first attempt.
	 * REQUEST SENSE on a retry targets the separate sense slot, so the staged
	 * WRITE payload in s_data survives across retries. When s_data is cached,
	 * clean it to RAM so the UFS DMA reads committed data (the CPU does not
	 * touch s_data again in the write loop, so one clean covers every retry). */
	if (is_write) {
		memcpy((void *)s_data, buf, bytes);
#if UFS_DATA_CACHED
		dcache_clean((void *)s_data, bytes);
#endif
	}

	/* A UNIT ATTENTION can also surface on the first data access; drain and
	 * retry the same way as TUR. */
	for (i = 0; i < UA_RETRIES; i++) {
		volatile uint8_t *cdb;
		int cls;

		upiu_begin(UPIU_COMMAND, lun);
		cdb = &s_ucd->req.tsf[4];
		s_ucd->req.flags = is_write ? UPIU_FLAG_WRITE : UPIU_FLAG_READ;
		be32(&s_ucd->req.tsf[0], bytes);       /* expected transfer length */
		cdb[0] = is_write ? SCSI_WRITE10 : SCSI_READ10;
		cdb[1] = 0;                            /* FDL2 clears FUA */
		be32(&cdb[2], lba);
		be16(&cdb[7], (uint16_t)count);

#if UFS_DATA_CACHED
		/* READ: drop any stale/clean lines so the DMA fill is not shadowed and
		 * no line evicts over it (re-done each retry: a drain re-DMAs). */
		if (!is_write)
			dcache_clean_inval((void *)s_data, bytes);
#endif
		if (utp_exec(is_write ? UTRD_DW0_WRITE : UTRD_DW0_READ,
			     RSP_LEN_SCSI_DW, s_data, bytes) != SUCCESS)
			return ERROR;

		cls = scsi_rsp_class();
		if (cls == 0) {
			if (!is_write) {
#if UFS_DATA_CACHED
				/* Invalidate before the CPU reads, so the copy out sees
				 * the DMA'd RAM, not a stale cached copy. */
				dcache_inval((void *)s_data, bytes);
#endif
				memcpy(buf, (void *)s_data, bytes);
			}
			return SUCCESS;
		}
		if (cls != 1) {
			LOG("ufs: %s lba=%u rsp type=%02x resp=%02x status=%02x\n",
			    is_write ? "WRITE" : "READ", lba, s_ucd->rsp.type,
			    s_ucd->rsp.response, s_ucd->rsp.status);
			return ERROR;
		}
		LOG("ufs: %s lba=%u check-cond -> request sense\n",
		    is_write ? "WRITE" : "READ", lba);
		scsi_request_sense(lun);
		mdelay(10);
	}
	LOG("ufs: %s lba=%u still check-cond after %u drains\n",
	    is_write ? "WRITE" : "READ", lba, UA_RETRIES);
	return ERROR;
}

/* ---------------------------------------------------------- base sweep */

/* Point UTRL at `base`, start the list, and issue a single NOP. Returns true
 * if the controller performed ANY writeback (OCS left its seed, or a response
 * UPIU appeared) -- i.e. this base is reachable by the completion DMA. A bad
 * OCS still counts as reachable; the NOP retries after adoption settle it. */
static bool probe_base(uint32_t base)
{
	volatile uint32_t *s0 = (volatile uint32_t *)(uintptr_t)base;
	volatile uint32_t *s1 =
		(volatile uint32_t *)(uintptr_t)(base + UFS_UCD_OFF);
	uint32_t cnt;
	bool reached;

	/* SRAM-backed? Write a sentinel across the descriptor + UCD start and
	 * read it back; an unbacked window reads back garbage -> skip. */
	*s0 = 0xa5a5a5a5u;
	*s1 = 0x5a5a5a5au;
	dsb();
	if (*s0 != 0xa5a5a5a5u || *s1 != 0x5a5a5a5au) {
		LOG("ufs: probe base=%08x not backed (rb %08x %08x)\n",
		    base, *s0, *s1);
		return false;
	}

	bind_base(base);
	memset((void *)s_utrd, 0, sizeof(*s_utrd));
	memset((void *)s_ucd, 0, sizeof(*s_ucd));
	dsb();

	/* Retarget the transfer list at this base and wait until it is ready. */
	writel(0, UFS(UFS_UTRLRSR));                /* stop */
	writel(lo32(s_utrd), UFS(UFS_UTRLBA));
	writel(hi32(s_utrd), UFS(UFS_UTRLBAU));
	writel(BIT(0), UFS(UFS_UTRLRSR));           /* run */
	for (cnt = TMO_LIST_MS; cnt; cnt--) {
		if (readl(UFS(UFS_HCS)) & HCS_UTRLRDY)
			break;
		mdelay(1);
	}
	if (!cnt) {
		LOG("ufs: probe base=%08x UTRLRDY stuck (hcs=%08x)\n",
		    base, readl(UFS(UFS_HCS)));
		return false;
	}

	upiu_begin(UPIU_NOP_OUT, 0);
	(void)utp_exec(UTRD_DW0_CMD, RSP_LEN_SHORT_DW, NULL, 0);

	reached = (s_utrd->ocs & OCS_MASK) != OCS_INVALID ||
		  s_ucd->rsp.type != 0;
	LOG("ufs: probe base=%08x dbr_rb=%08x ocs=%x rsp=%02x -> %s\n",
	    base, s_last_dbr, s_utrd->ocs & OCS_MASK, s_ucd->rsp.type,
	    reached ? "REACHED" : "silent");
	return reached;
}

/* --------------------------------------------------------- HS gear switch */

/* Result of ufs_switch_hs(). */
enum { HS_BROKEN = -1, HS_SWITCHED = 0, HS_SKIPPED = 1 };

/* Raise the UniPro link from the default low-speed (PWM-G1) mode established by
 * DME_LINKSTARTUP toward HS-G3, 2 lanes, rate B. Capability-gated: reads the
 * LOCAL and PEER max RX HS gear (PA_MAXRXHSGEAR via DME_GET + DME_PEER_GET) and
 * the connected lane counts, then targets min(G3, local, peer) gear over
 * min(2, connected) lanes -- so a device below G3, or with one lane, is never
 * forced into an impossible mode. Returns:
 *   HS_SKIPPED  -- declined BEFORE triggering the change; link untouched, safe.
 *   HS_SWITCHED -- the power-mode change completed; link now at HS.
 *   HS_BROKEN   -- the change was triggered but did not complete cleanly; the
 *                  link state is uncertain and the caller MUST re-init to
 *                  recover a known-good low-speed link.
 * Call after fDeviceInit and before the first descriptor read. */
static int ufs_switch_hs(void)
{
	uint32_t lgear = 0, pgear = 0, ctxl = 0, crxl = 0, is = 0, hcs = 0, cnt;
	uint32_t txg = 0, rxg = 0, txl = 0, rxl = 0, pm = 0, gear, lanes;

	/* Max HS gear the local PHY supports -- required. */
	if (dme_get(PA_MAXRXHSGEAR, &lgear) != SUCCESS) {
		LOG("ufs: HS local gear-cap read failed, staying at PWM-G1\n");
		return HS_SKIPPED;
	}
	/* Peer (device) max HS gear -- best-effort: if DME_PEER_GET is unsupported
	 * or times out, fall back to the local cap rather than forgoing HS. */
	if (dme_peer_get(PA_MAXRXHSGEAR, &pgear) != SUCCESS) {
		LOG("ufs: HS peer gear-cap read failed, using local cap only\n");
		pgear = lgear;
	}
	if (lgear == 0 || pgear == 0) {
		LOG("ufs: no HS capability (local=%u peer=%u), staying at PWM-G1\n",
		    lgear, pgear);
		return HS_SKIPPED;
	}
	gear = UFS_HS_GEAR;
	if (gear > lgear)
		gear = lgear;
	if (gear > pgear)
		gear = pgear;

	/* Connected lane counts bound how many lanes we may activate. */
	(void)dme_get(PA_CONNECTEDTXDATALANES, &ctxl);
	(void)dme_get(PA_CONNECTEDRXDATALANES, &crxl);
	lanes = UFS_HS_LANES;
	if (ctxl && lanes > ctxl)
		lanes = ctxl;
	if (crxl && lanes > crxl)
		lanes = crxl;
	if (lanes == 0)
		lanes = 1;
	LOG("ufs: HS caps gear local=%u peer=%u lanes tx=%u rx=%u -> target g%u x%u\n",
	    lgear, pgear, ctxl, crxl, gear, lanes);

	/* Target mode: HS-G<gear>, <lanes> lanes, rate B, terminated, FAST both. */
	dme_set(PA_TXGEAR, gear);
	dme_set(PA_RXGEAR, gear);
	dme_set(PA_ACTIVETXDATALANES, lanes);
	dme_set(PA_ACTIVERXDATALANES, lanes);
	dme_set(PA_HSSERIES, HS_SERIES_B);
	dme_set(PA_TXTERMINATION, 1);
	dme_set(PA_RXTERMINATION, 1);

	/* Power-mode-change local timing (JEDEC/mainline standard values). */
	dme_set(PA_PWRMODEUSERDATA0, PWR_DL_FC0_PROT_TO);
	dme_set(PA_PWRMODEUSERDATA1, PWR_DL_TC0_REPLAY_TO);
	dme_set(PA_PWRMODEUSERDATA2, PWR_DL_AFC0_REQ_TO);
	dme_set(PA_PWRMODEUSERDATA3, 0);
	dme_set(PA_PWRMODEUSERDATA4, 0);
	dme_set(PA_PWRMODEUSERDATA5, 0);
	dme_set(DME_LOCAL_FC0_PROT_TO, PWR_DL_FC0_PROT_TO);
	dme_set(DME_LOCAL_TC0_REPLAY_TO, PWR_DL_TC0_REPLAY_TO);
	dme_set(DME_LOCAL_AFC0_REQ_TO, PWR_DL_AFC0_REQ_TO);

	/* Writing PA_PWRMode triggers the change; its completion is signalled by
	 * IS.UPMS (not the UIC-command-complete bit), so clear UPMS first. Any
	 * failure from here on may have left the link mid-change -> HS_BROKEN. */
	writel(IS_UPMS, UFS(UFS_IS));
	if (dme_set(PA_PWRMODE, PWRMODE_FAST_FAST) != SUCCESS) {
		LOG("ufs: PA_PWRMode set failed -- link uncertain, re-init\n");
		return HS_BROKEN;
	}

	for (cnt = TMO_PWRMODE_MS; cnt; cnt--) {
		is = readl(UFS(UFS_IS));
		if (is & IS_UPMS)
			break;
		mdelay(1);
	}
	hcs = readl(UFS(UFS_HCS));
	if (!(is & IS_UPMS)) {
		LOG("ufs: HS switch no UPMS (hcs=%08x is=%08x) -- link uncertain, "
		    "re-init\n", hcs, is);
		return HS_BROKEN;
	}
	writel(IS_UPMS, UFS(UFS_IS));                    /* W1C ack */
	if (HCS_UPMCRS(hcs) != UPMCRS_PWR_LOCAL) {
		LOG("ufs: HS switch UPMCRS=%u (hcs=%08x is=%08x) -- link uncertain, "
		    "re-init\n", HCS_UPMCRS(hcs), hcs, is);
		return HS_BROKEN;
	}

	/* Report the granted mode read back from the link. */
	dme_get(PA_TXGEAR, &txg);
	dme_get(PA_RXGEAR, &rxg);
	dme_get(PA_ACTIVETXDATALANES, &txl);
	dme_get(PA_ACTIVERXDATALANES, &rxl);
	dme_get(PA_PWRMODE, &pm);
	LOG("ufs: gear now tx=g%u rx=g%u lanes=%u/%u rate=B pwrmode=%02x\n",
	    txg, rxg, txl, rxl, pm);
	return HS_SWITCHED;
}

/* ---------------------------------------------------------------- init */

/* One controller bring-up pass: HCE reset -> UIC ready -> link startup ->
 * task-mgmt list -> descriptor-base sweep -> NOP -> fDeviceInit. Leaves the
 * link at the default (PWM-G1) gear. Returns SUCCESS/ERROR; safe to re-run
 * (the HCE reset fully re-resets the controller). */
static int ufs_bringup(void)
{
	uint32_t cnt, i;
	bool adopted = false;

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
	LOG("ufs: HCE up cap=%08x ver=%08x\n",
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
	LOG("ufs: link up hcs=%08x is=%08x uecpa=%08x\n",
	    readl(UFS(UFS_HCS)), readl(UFS(UFS_IS)), readl(UFS(UFS_UECPA)));

	/* Program the (unused but required) task-management list once, in the
	 * window's top page, and start it. The transfer list is programmed per
	 * candidate inside probe_base(). */
	memset((void *)s_utmrd, 0, sizeof(*s_utmrd));
	s_utmrd->ocs = OCS_INVALID;
	dsb();
	writel(lo32(s_utmrd), UFS(UFS_UTMRLBA));
	writel(hi32(s_utmrd), UFS(UFS_UTMRLBAU));
	writel(BIT(0), UFS(UFS_UTMRLRSR));
	for (cnt = TMO_LIST_MS; cnt; cnt--) {
		if (readl(UFS(UFS_HCS)) & HCS_UTMRLRDY)
			break;
		mdelay(1);
	}
	if (!cnt) {
		LOG("ufs: UTMRL not ready (hcs=%08x)\n", readl(UFS(UFS_HCS)));
		return ERROR;
	}

	/* Reachability sweep: adopt the first base the controller completes a
	 * NOP into. */
	for (i = 0; i < ARRAY_SIZE(s_cand); i++) {
		if (probe_base(s_cand[i])) {
			bind_base(s_cand[i]);
			adopted = true;
			LOG("ufs: adopted descriptor base=%08x\n", s_cand[i]);
			break;
		}
	}
	if (!adopted) {
		LOG("ufs: no descriptor base completed -- controller never "
		    "wrote back (dbr_rb last=%08x)\n", s_last_dbr);
		return ERROR;
	}

	/* Device init: NOP handshake (now at the adopted base), then
	 * fDeviceInit. */
	if (ufs_nop() != SUCCESS)
		return ERROR;
	LOG("ufs: NOP ok\n");
	if (ufs_device_init() != SUCCESS)
		return ERROR;
	return SUCCESS;
}

int ufs_init(void)
{
	int attempt;

	s_ready = false;
	memset(&s_info, 0, sizeof(s_info));

	s_utmrd = (volatile ufs_utmrd_t *)(uintptr_t)UFS_UTMRD_ADDR;
#if UFS_DATA_CACHED
	/* Fixed CACHED bulk-data bounce (maintenance in scsi_rw10); not bound to a
	 * candidate base. In the uncached-arena fallback bind_base() sets it. */
	s_data = (volatile uint8_t *)(uintptr_t)DA_UFS_DATA_ADDR;
#endif
	bind_base(s_cand[0]);

	LOG("ufs: init begin base=%08x dma=%08x+%x data=%08x%s\n",
	    (uint32_t)UFS_BASE_ADDR, (uint32_t)UFS_DMA_BASE,
	    (uint32_t)UFS_DMA_SIZE, (uint32_t)(uintptr_t)s_data,
	    UFS_DATA_CACHED ? " (cached)" : " (uncached)");

	/* SoC M-PHY + clocks + regulators (per-SoC, like usb_phy_init). Done once;
	 * a re-init below only re-resets the controller (HCE), which re-establishes
	 * the link at the default gear -- the M-PHY config persists. */
	ufs_phy_init();

	/* Bring the controller up, then raise the link to HS. On a clean switch or
	 * a safe pre-trigger decline the link is good; on HS_BROKEN the link is
	 * uncertain, so disable HS and re-run the whole bring-up once to recover
	 * the proven PWM-G1 link. */
	for (attempt = 0; attempt < 2; attempt++) {
		int hs;

		if (ufs_bringup() != SUCCESS)
			return ERROR;
		if (s_hs_disabled)
			break;
		hs = ufs_switch_hs();
		if (hs != HS_BROKEN)
			break;
		s_hs_disabled = true;
		LOG("ufs: HS switch left link uncertain -- re-init at PWM-G1\n");
	}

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
	return scsi_rw10((uint8_t)lun, lba, count, (uint8_t *)buf, true);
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
