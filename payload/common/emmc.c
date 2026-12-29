/*
 * eMMC driver for the Unisoc/Spreadtrum download agent.
 *
 * STORAGE-TYPE NOTE: qogirl6/UMS9230 boards ship with EITHER eMMC (SDHCI at
 * EMMC_BASE_ADDR) or UFS (UFSHCI at 0x20200000); the BootROM strap at
 * 0x6400002C bit[1:0] selects which (==3 -> eMMC, else UFS). This driver is for
 * the eMMC variant. It has NOT been exercised on hardware for UMS9230: the
 * reference unit (DOOGEE Note56X Pro) is a UFS device, so its SDHCI bus is empty
 * and `init emmc` there fails at CMD1 (SEND_OP_COND) with a Command Timeout --
 * expected, nothing is on the bus. The command-engine, clock-divider and reset
 * sequence were cross-checked against the stock vendor eMMC SPL and match; the
 * driver is believed correct for an actual eMMC-variant qogirl6 board but is
 * carried as UNVERIFIED-ON-HARDWARE until one is available. For UFS units use
 * the UFS driver instead. (See also the vendor-confirmed eMMC deltas noted in
 * the project memory: vddgen0 IO rail, SDHCI +0x208 delay-inversion, pre/post
 * CMD0 delays, cmd-inhibit wait, clock mux 4.)
 *
 * SDHCI "v40" in Host Version 4 mode, SDMA with 64-bit addressing. This
 * controller is DMA-only: the Transfer Mode DMA-Enable bit reads back as 1 even
 * when written 0, so the Buffer Data Port (PIO) path is never taken by the
 * hardware. Every data command therefore programs the SDMA system address
 * (ADMA2 addr register, used as the SDMA address in Host Version 4 mode) to the
 * caller's buffer before issuing.
 *
 * IMPORTANT: the eMMC SDMA master can only reach the LOW iRAM window (verified
 * on real SC9832E hardware -- block-DMA writes below 0x5000 land, writes at
 * 0x5000+ are silently dropped). The DA image loads at 0x5000, so every buffer
 * handed to a data command MUST live in the reachable window below it (the
 * block dmabuf and the EXT_CSD scratch are pinned there). A buffer at 0x5000+
 * completes with Transfer Complete but no data ever appears -- stale zeros.
 *
 * The BSP driver is read-only; the WRITE (CMD24/25) and ERASE (CMD35/36/38)
 * paths and the RPMB partition selector here are our own, following the same
 * command-compose conventions.
 */
#include "emmc.h"
#include "emmc_regs.h"
#include "cache.h"
#include "common.h"
#include "log.h"

#define EMMC_BASE_CLOCK   384000000u
#define EMMC_CLK_ID       400000u      /* identification mode clock  */
#define EMMC_CLK_XFER     48000000u    /* high-speed transfer clock  */

/* Per-command completion timeouts (microsecond poll budget). */
#define TMO_CMD           100000u      /* 100 ms */
#define TMO_DATA          1000000u     /* 1 s    */
#define TMO_BUSY          5000000u     /* 5 s (erase/switch busy)    */

static emmc_info_t s_info;
static uint32_t    s_resp[4];
static uint32_t    s_cur_part = 0xffffffffu;
static bool        s_ready;

/* -------------------------------------------------------- clock helpers */

static void sd_clk(bool on)
{
	if (on) {
		EMMC->EMMC_CLK_CTRL |= CLK_SD_EN;
	} else if (EMMC->EMMC_CLK_CTRL & CLK_SD_EN) {
		EMMC->EMMC_CLK_CTRL &= ~CLK_SD_EN;
		mdelay(1);
	}
}

static int internal_clk_on(void)
{
	int cnt = 100000;
	EMMC->EMMC_CLK_CTRL |= CLK_INT_EN;
	while (!(EMMC->EMMC_CLK_CTRL & CLK_INT_STABLE) && --cnt)
		udelay(1);
	return cnt ? SUCCESS : ERROR;
}

/* Program the SDCLK divider for the requested bus clock, mirroring the BSP's
 * 2x-source divider math exactly. */
static void clk_freq_set(uint32_t target)
{
	uint32_t base = EMMC_BASE_CLOCK;
	uint32_t div, reg;

	if (base < target * 2) {
		div = 0;
	} else {
		div = base / (target * 2);
		if ((base / (div ? div : 1)) > target * 2)
			div++;
	}
	if (div % 2)
		div = (div + 1) / 2;
	else
		div = div / 2;

	reg = EMMC->EMMC_CLK_CTRL;
	reg &= ~(0x3ffu << CLK_DIV_SHIFT);
	reg |= ((div >> 8) & 0x3u) << 6;
	reg |= (div & 0xffu) << 8;
	EMMC->EMMC_CLK_CTRL = reg;
}

static void set_clk(uint32_t target)
{
	sd_clk(false);
	clk_freq_set(target);
	sd_clk(true);
}

static void reset_all(void)
{
	int cnt = 100000;
	sd_clk(false);
	EMMC->EMMC_CLK_CTRL |= CLK_RST_ALL;
	while ((EMMC->EMMC_CLK_CTRL & CLK_RST_ALL) && --cnt)
		udelay(1);
	/* RESET_ALL wipes the register, clearing SDHCI_HW_RESET_CARD and so
	 * holding the eMMC in hardware reset (it then ignores every command).
	 * Release it and give the card its reset-recovery time before CMD0. */
	EMMC->EMMC_CLK_CTRL |= CLK_HW_RESET_CARD;
	mdelay(2);
}

static void reset_cmd_dat(void)
{
	int cnt = 100000;
	EMMC->EMMC_CLK_CTRL |= (CLK_RST_CMD | CLK_RST_DAT);
	while ((EMMC->EMMC_CLK_CTRL & (CLK_RST_CMD | CLK_RST_DAT)) && --cnt)
		udelay(1);
}

/* -------------------------------------------------------- command engine */

static int wait_done(uint32_t done_bit, uint32_t timeout_us)
{
	while (timeout_us--) {
		uint32_t s = EMMC->INT_STA;

		if (s & (INT_ERR | INT_ERR_MASK)) {
			LOG("emmc: int err sta=%08x\n", s);
			EMMC->INT_STA = s;      /* W1C */
			return ERROR;
		}
		if (s & done_bit) {
			EMMC->INT_STA = done_bit;
			return SUCCESS;
		}
		if (s & INT_DMA) {
			/* SDMA paused at a buffer boundary. Ack first, then
			 * re-write the address the controller advanced to: with
			 * 64-bit addressing it is the write to the HIGH word
			 * that restarts the engine, so it must come last. */
			uint32_t lo, hi;

			EMMC->INT_STA = INT_DMA;
			lo = EMMC->SYS_ADDR_L;
			hi = EMMC->SYS_ADDR_H;
			EMMC->SYS_ADDR_L = lo;
			EMMC->SYS_ADDR_H = hi;
		}
		udelay(1);
	}
	LOG("emmc: cmd timeout (want %08x)\n", done_bit);
	return ERROR;
}

static int emmc_cmd(uint32_t idx, uint32_t arg, uint32_t resp, uint32_t tm,
		    bool data, uint32_t bsize, uint32_t bcnt, void *buf,
		    uint32_t timeout_us)
{
	uint32_t cmdreg, done_bit;
	int ret;

	EMMC->INT_STA = 0xffffffffu;        /* clear stale status */

	if (data) {
		uint64_t pa = (uint64_t)(uintptr_t)buf;
		uint32_t dlen = bsize * bcnt;

		/* DMA is not cache-coherent: hand the buffer off via RAM. A read
		 * (DMA writes buf) needs stale lines dropped first; a write (DMA
		 * reads buf) needs the CPU's data committed to RAM. */
		if (tm & TM_DIR_READ)
			dcache_clean_inval(buf, dlen);
		else
			dcache_clean(buf, dlen);

		/* SDMA system address (Host Version 4: in the ADMA2 addr regs).
		 * The high word is written last; it arms the engine. */
		EMMC->SYS_ADDR_L = (uint32_t)(pa & 0xffffffffu);
		EMMC->SYS_ADDR_H = (uint32_t)(pa >> 32);
		/* Block size [11:0] plus a 16 KiB SDMA buffer boundary in [14:12].
		 * The staging buffer never exceeds the boundary, so a transfer never
		 * crosses it -- no DMA-boundary interrupt servicing needed. */
		EMMC->DMA_BLK_SIZE = (bsize & 0xFFFu) | BLKSZ_SDMA_BOUND_16K;
		EMMC->DMA_BLK_COUNT = bcnt;            /* V4 32-bit block count */
	}

	EMMC->CMD_ARGUMENT = arg;

	/* DMA-only controller: tm carries TM_DMA_EN for data commands. The
	 * caller sets the direction/multi/block-count flags per command, exactly
	 * as the BSP's command table does: single-block reads use DMA|READ with
	 * NO Block Count Enable (setting it without Multi-Block makes this
	 * controller run a 0-block transfer); multi-block adds BLK_CNT_EN|MULTI. */
	cmdreg = CMD_INDEX(idx) | resp | tm |
		 (data ? CMD_DATA_PRESENT : 0);
	EMMC->CMD_TRANSMODE = cmdreg;

	if (data) {
		ret = wait_done(INT_XFER_COMPLETE, timeout_us);
		dsb();          /* order the DMA writes before the CPU reads buf */
		if (tm & TM_DIR_READ)   /* drop stale cache so the CPU sees RAM */
			dcache_inval(buf, bsize * bcnt);
	} else {
		done_bit = (resp == RSP_R1B) ? INT_XFER_COMPLETE
					     : INT_CMD_COMPLETE;
		ret = wait_done(done_bit, timeout_us);
	}

	s_resp[0] = EMMC->RSP0;
	s_resp[1] = EMMC->RSP1;
	s_resp[2] = EMMC->RSP2;
	s_resp[3] = EMMC->RSP3;

	reset_cmd_dat();
	return ret;
}

/* CMD13: wait until the card reports READY_FOR_DATA. */
static int wait_card_ready(void)
{
	int cnt = 100000;
	while (cnt--) {
		if (emmc_cmd(MMC_SEND_STATUS, (uint32_t)s_info.rca << 16,
			     RSP_R1, 0, false, 0, 0, NULL, TMO_CMD) != SUCCESS)
			return ERROR;
		if (s_resp[0] & BIT(8))         /* READY_FOR_DATA */
			return SUCCESS;
		udelay(50);
	}
	return ERROR;
}

static int emmc_switch(uint32_t index, uint32_t value)
{
	if (emmc_cmd(MMC_SWITCH_CMD, SWITCH_ARG(index, value), RSP_R1B,
		     0, false, 0, 0, NULL, TMO_BUSY) != SUCCESS)
		return ERROR;
	return wait_card_ready();
}

static int select_partition(uint32_t partition)
{
	uint32_t access;

	if (partition == s_cur_part)
		return SUCCESS;

	switch (partition) {
	case EMMC_PART_USER:  access = PART_ACCESS_USER;  break;
	case EMMC_PART_BOOT1: access = PART_ACCESS_BOOT1; break;
	case EMMC_PART_BOOT2: access = PART_ACCESS_BOOT2; break;
	case EMMC_PART_RPMB:  access = PART_ACCESS_RPMB;  break;
	default: return ERROR;
	}

	if (emmc_switch(EXT_CSD_PARTITION_CONFIG,
			PART_CFG_BOOT_EN | access) != SUCCESS) {
		LOG("emmc: partition switch to %u failed\n", partition);
		return ERROR;
	}
	s_cur_part = partition;
	return SUCCESS;
}

/* ---------------------------------------------------------------- init */

int emmc_init(void)
{
	/* EXT_CSD is a 512-byte DMA read, so its buffer must be reachable by the
	 * eMMC SDMA master. On sc9832e that means the low iRAM window (see the
	 * dmabuf note in proto.c): a .bss buffer at 0x5000+ would read back as
	 * stale zeros. That SoC pins it via DA_EXTCSD_ADDR (soc.h), clear of the
	 * block dmabuf; a SoC without that macro uses an aligned .bss buffer. */
#ifdef DA_EXTCSD_ADDR
	uint8_t *const ext_csd = (uint8_t *)(uintptr_t)DA_EXTCSD_ADDR;
#else
	static uint8_t ext_csd_buf[512] __attribute__((aligned(64)));
	uint8_t *const ext_csd = ext_csd_buf;
#endif

	s_ready = false;
	s_cur_part = 0xffffffffu;
	memset(&s_info, 0, sizeof(s_info));
	s_info.block_size = EMMC_BLOCK_SIZE;
	s_info.rca = 1;

	LOG("emmc: init begin base=%p clkctrl=%08x\n",
	    (void *)EMMC, EMMC->EMMC_CLK_CTRL);

	/* Same order as the BSP: controller reset, clocks, then mode select.
	 * Note: this controller is external-PMIC powered -- the SDHCI Power
	 * Control byte in HOST_CTL1[15:8] is not implemented (reads back 0), so
	 * VCC comes solely from the PMIC vddemmccore LDO brought up in plat. */
	reset_all();

	/* Data timeout counter = max. */
	EMMC->EMMC_CLK_CTRL =
		(EMMC->EMMC_CLK_CTRL & ~(0xfu << CLK_TIMEOUT_SHIFT)) |
		(0xfu << CLK_TIMEOUT_SHIFT);

	/* Identification clock, 1-bit bus. */
	clk_freq_set(EMMC_CLK_ID);
	if (internal_clk_on() != SUCCESS) {
		LOG("emmc: internal clock not stable\n");
		return ERROR;
	}
	sd_clk(true);
	LOG("emmc: int clock stable\n");
	EMMC->HOST_CTL2 |= HC2_ENABLE_64BIT;        /* 64-bit addressing     */
	EMMC->HOST_CTL1 &= ~HC1_DMA_SEL_MASK;       /* SDMA                  */
	EMMC->HOST_CTL1 &= ~(HC1_BUSWIDTH_4BIT | HC1_BUSWIDTH_8BIT);
	EMMC->INT_STA_EN = INT_ENABLE_MASK;
	EMMC->INT_SIG_EN = 0;                       /* polled, no IRQ line   */

	/* CMD0: go idle. */
	LOG("emmc: CMD0 go-idle\n");
	emmc_cmd(MMC_GO_IDLE_STATE, 0, RSP_NONE, 0, false, 0, 0, NULL, TMO_CMD);
	mdelay(2);

	/* CMD1: send op cond, poll power-up (OCR bit31). A present, clocked card
	 * ACKs every CMD1 while it ramps (busy bit 0) and sets bit31 within ~1 s;
	 * it does NOT return a command error. So bound the poll two ways: ~2 s of
	 * "still ramping" (SUCCESS, busy=0), OR a few consecutive hard command
	 * errors -- which mean the bus/clock is wrong, not a slow card, so there
	 * is nothing to wait for. Either way emmc_init returns a NAK quickly
	 * instead of spinning for ~100 s and starving the command loop. */
	LOG("emmc: CMD1 op-cond\n");
	{
		int cnt = 400;        /* ~2 s at 5 ms/iteration while ramping */
		int err = 0;
		int ok = 0;
		while (cnt--) {
			int r = emmc_cmd(MMC_SEND_OP_COND, MMC_OCR_ARG, RSP_R3,
					 0, false, 0, 0, NULL, TMO_CMD);
			if (r != SUCCESS) {
				if (++err >= 3) {
					LOG("emmc: CMD1 cmd-error x%d\n", err);
					break;
				}
				continue;
			}
			err = 0;
			if (s_resp[0] & MMC_OCR_POWERUP) {
				ok = 1;
				break;
			}
			mdelay(5);
		}
		if (!ok) {
			LOG("emmc: CMD1 no power-up (last ocr=%08x)\n", s_resp[0]);
			return ERROR;
		}
		LOG("emmc: powered up ocr=%08x\n", s_resp[0]);
	}

	/* CMD2: all send CID. */
	LOG("emmc: CMD2 all-send-cid\n");
	if (emmc_cmd(MMC_ALL_SEND_CID, 0, RSP_R2, 0, false, 0, 0, NULL,
		     TMO_CMD) != SUCCESS) {
		LOG("emmc: CMD2 failed\n");
		return ERROR;
	}
	s_info.cid[0] = s_resp[0];
	s_info.cid[1] = s_resp[1];
	s_info.cid[2] = s_resp[2];
	s_info.cid[3] = s_resp[3];

	/* CMD3: set RCA. CMD7: select. */
	LOG("emmc: CMD3 set-rca\n");
	if (emmc_cmd(MMC_SET_RELATIVE_ADDR, (uint32_t)s_info.rca << 16, RSP_R1,
		     0, false, 0, 0, NULL, TMO_CMD) != SUCCESS) {
		LOG("emmc: CMD3 failed\n");
		return ERROR;
	}
	LOG("emmc: CMD7 select\n");
	if (emmc_cmd(MMC_SELECT_CARD, (uint32_t)s_info.rca << 16, RSP_R1,
		     0, false, 0, 0, NULL, TMO_CMD) != SUCCESS) {
		LOG("emmc: CMD7 failed\n");
		return ERROR;
	}

	/* CMD8: read EXT_CSD (512 bytes, single block) to learn capacity. */
	LOG("emmc: CMD8 ext-csd read (buf=%p)\n", (void *)ext_csd);
	if (emmc_cmd(MMC_SEND_EXT_CSD, 0, RSP_R1, TM_DMA_EN | TM_DIR_READ,
		     true, 512, 1, ext_csd, TMO_DATA) != SUCCESS) {
		LOG("emmc: EXT_CSD read failed\n");
		return ERROR;
	}
	s_info.sec_count = (uint32_t)ext_csd[EXT_CSD_SEC_COUNT] |
			   ((uint32_t)ext_csd[EXT_CSD_SEC_COUNT + 1] << 8) |
			   ((uint32_t)ext_csd[EXT_CSD_SEC_COUNT + 2] << 16) |
			   ((uint32_t)ext_csd[EXT_CSD_SEC_COUNT + 3] << 24);

	/* CMD6: high-speed timing, then raise the bus clock. */
	if (emmc_switch(EXT_CSD_HS_TIMING, EXT_CSD_HS_TIMING_HS) == SUCCESS)
		s_info.hs = 1;
	set_clk(EMMC_CLK_XFER);

	/* CMD6: 8-bit bus, then switch the controller to match. */
	if (emmc_switch(EXT_CSD_BUS_WIDTH, EXT_CSD_BUS_WIDTH_8) == SUCCESS) {
		EMMC->HOST_CTL1 &= ~HC1_BUSWIDTH_4BIT;
		EMMC->HOST_CTL1 |= HC1_BUSWIDTH_8BIT;
		s_info.bus_width = 8;
	} else {
		s_info.bus_width = 1;
	}

	/* CMD16: block length 512. */
	emmc_cmd(MMC_SET_BLOCKLEN, EMMC_BLOCK_SIZE, RSP_R1, 0, false, 0, 0,
		 NULL, TMO_CMD);

	/* We boot in the USER partition. */
	s_cur_part = EMMC_PART_USER;
	s_ready = true;

	LOG("emmc: ready, %u sectors (%u MiB), %u-bit%s\n",
	    s_info.sec_count, (uint32_t)(((uint64_t)s_info.sec_count * 512) >> 20),
	    s_info.bus_width, s_info.hs ? " HS" : "");
	return SUCCESS;
}

const emmc_info_t *emmc_get_info(void)
{
	return &s_info;
}

/* ----------------------------------------------------------- block I/O */

static int rw(uint32_t partition, uint32_t lba, uint32_t count, void *buf,
	      bool is_write)
{
	uint32_t cmd, tm;
	int ret;

	if (!s_ready || count == 0)
		return ERROR;

	if (select_partition(partition) != SUCCESS)
		return ERROR;

	/* The BSP checks READY_FOR_DATA before every transfer. */
	if (wait_card_ready() != SUCCESS) {
		ret = ERROR;
		goto out;
	}

	if (count > 1) {
		cmd = is_write ? MMC_WRITE_MULTIPLE_BLOCK : MMC_READ_MULTIPLE_BLOCK;
		tm = TM_DMA_EN | TM_BLK_CNT_EN | TM_MULTIBLK;
	} else {
		cmd = is_write ? MMC_WRITE_BLOCK : MMC_READ_SINGLE_BLOCK;
		tm = TM_DMA_EN;
	}
	if (!is_write)
		tm |= TM_DIR_READ;

	ret = emmc_cmd(cmd, lba, RSP_R1, tm, true, EMMC_BLOCK_SIZE, count, buf,
		       TMO_DATA);

	/* Multi-block transfers are ended with an explicit CMD12, sent even after
	 * a failed transfer so that the card leaves the data state. The BSP boot
	 * code never uses the controller's Auto-CMD12. */
	if (count > 1 &&
	    emmc_cmd(MMC_STOP_TRANSMISSION, 0, RSP_R1B, 0, false, 0, 0, NULL,
		     TMO_BUSY) != SUCCESS)
		ret = ERROR;

	/* Let programming finish before we report a write as done. */
	if (is_write && wait_card_ready() != SUCCESS)
		ret = ERROR;

out:
	/* Always restore USER so the next op has a known partition. */
	if (partition != EMMC_PART_USER)
		select_partition(EMMC_PART_USER);

	return ret;
}

int emmc_read(uint32_t partition, uint32_t lba, uint32_t count, uint8_t *buf)
{
	return rw(partition, lba, count, buf, false);
}

int emmc_write(uint32_t partition, uint32_t lba, uint32_t count,
	       const uint8_t *buf)
{
	return rw(partition, lba, count, (void *)buf, true);
}

int emmc_erase(uint32_t partition, uint32_t lba, uint32_t count)
{
	int ret = ERROR;

	if (!s_ready || count == 0)
		return ERROR;
	if (select_partition(partition) != SUCCESS)
		return ERROR;

	/* CMD35 start, CMD36 end (inclusive last block), CMD38 erase. */
	if (emmc_cmd(MMC_ERASE_GROUP_START, lba, RSP_R1, 0, false, 0, 0, NULL,
		     TMO_CMD) != SUCCESS)
		goto out;
	if (emmc_cmd(MMC_ERASE_GROUP_END, lba + count - 1, RSP_R1, 0, false, 0,
		     0, NULL, TMO_CMD) != SUCCESS)
		goto out;
	if (emmc_cmd(MMC_ERASE, 0, RSP_R1B, 0, false, 0, 0, NULL, TMO_BUSY)
	    != SUCCESS)
		goto out;
	ret = wait_card_ready();

out:
	if (partition != EMMC_PART_USER)
		select_partition(EMMC_PART_USER);
	return ret;
}
