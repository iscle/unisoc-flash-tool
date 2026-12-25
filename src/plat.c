/*
 * Minimal platform bring-up for the download agent (no DRAM).
 *
 * The payload is loaded and run by the BootROM, which has already configured
 * the PLLs (TWPLL is up — it feeds the USB and eMMC clocks the ROM itself
 * used to download us) and usually the PMIC. We therefore do NOT re-run the
 * PLL/clock-tree setup (re-tuning live PLLs under a running USB link is
 * risky); we only perform the defensive, idempotent enables the eMMC path
 * needs that the ROM may not have done:
 *   - ADI (SPI-to-PMIC) controller enable,
 *   - eMMC core LDO power-on via the SC2721 PMIC,
 *   - eMMC AHB clock gate + controller soft-reset,
 *   - eMMC 2x clock source select (twpll_384m).
 *
 * All register facts are from the SharkLE / SC2721 BSP headers; no BSP code
 * is reused.
 */
#include "plat.h"
#include "log.h"

/* ------------------------------------------------------------------ ADI */

void adi_init(void)
{
	/* Enable + soft-reset the ADI controller in the AON domain. */
	setbits32(REG_AON_APB_EB0, BIT_ADI_EB);
	setbits32(REG_AON_APB_RST0, BIT_ADI_SOFT_RST);
	udelay(2);
	clrbits32(REG_AON_APB_RST0, BIT_ADI_SOFT_RST);

	/* Channel priorities -> 0, and select 2-line transfer mode. */
	writel(0, REG_ADI_CHNL_PRIL);
	writel(0, REG_ADI_CHNL_PRIH);
	setbits32(REG_ADI_GSSI_CFG1, ADI_START2LINE);
}

static int adi_addr_ok(uintptr_t reg)
{
	return (reg >= ADI_SLAVE_BASE && reg <= (ADI_SLAVE_BASE + ADI_SLAVE_SIZE));
}

int adi_read(uintptr_t ana_reg)
{
	uint32_t val;
	int cnt = 200000;

	if (!adi_addr_ok(ana_reg))
		return ERROR;

	/* Issue the read command; RD_DATA[31] is set until the read completes. */
	writel((uint32_t)ana_reg, REG_ADI_RD_CMD);
	do {
		val = readl(REG_ADI_RD_DATA);
	} while ((val & ADI_RD_BUSY) && --cnt);

	if (cnt == 0)
		return ERROR;

	return (int)(val & ADI_RD_VALU_MASK);
}

void adi_write(uintptr_t ana_reg, uint16_t val)
{
	int cnt;

	if (!adi_addr_ok(ana_reg))
		return;

	/* Wait for room in the write FIFO, push the value, then drain so the
	 * write is synchronous (the LDO/clk changes must be visible before we
	 * proceed). Both waits are timeout-bounded. */
	cnt = 100000;
	while ((readl(REG_ADI_FIFO_STS) & ADI_FIFO_FULL) && --cnt)
		;

	writel(val, ana_reg);

	cnt = 100000;
	while (!(readl(REG_ADI_FIFO_STS) & ADI_FIFO_EMPTY) && --cnt)
		udelay(1);
}

void adi_setclr(uintptr_t ana_reg, uint16_t set, uint16_t clr)
{
	int v = adi_read(ana_reg);
	if (v < 0) {
		LOG("adi: read %p failed\n", (void *)ana_reg);
		return;
	}
	adi_write(ana_reg, (uint16_t)(((uint32_t)v & ~(uint32_t)clr) | set));
}

/* -------------------------------------------------------------- bring-up */

void plat_bringup(void)
{
	LOG("plat: bring-up (no DRAM)\n");

	/* 1) ADI bus to the PMIC. */
	adi_init();
	LOG("plat: adi init done\n");

	/* 2) PMIC: unlock the power registers, then power up the eMMC core LDO
	 *    (3.0 V). Enable = clear the power-down bit. */
	adi_write(ANA_PWR_WR_PROT, PWR_WR_UNLOCK);
	adi_setclr(ANA_LDO_EMMCCORE_PD_REG, 0, BIT_LDO_EMMCCORE_PD);
	mdelay(10);
	LOG("plat: vddemmccore enabled (pd_reg=%p)\n",
	    (void *)ANA_LDO_EMMCCORE_PD_REG);

	/* 3) eMMC clock gate + controller soft reset + 2x source select. */
	setbits32(REG_AP_AHB_EB, BIT_AP_AHB_EMMC_EB);
	setbits32(REG_AP_AHB_RST, BIT_AP_AHB_EMMC_SOFT_RST);
	mdelay(1);
	clrbits32(REG_AP_AHB_RST, BIT_AP_AHB_EMMC_SOFT_RST);
	writel(EMMC_CLK_SRC_384M, REG_AP_CLK_EMMC_2X);
	LOG("plat: emmc clocks enabled (384MHz 2x src)\n");
}
