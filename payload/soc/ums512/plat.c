/*
 * Platform bring-up for the UMS512 (sharkl5pro, Unisoc Tiger T610/T618), no DRAM.
 *
 * Like the sharkle target, the payload is loaded and run by the BootROM, which
 * has configured the PLLs and usually the PMIC. We perform only the defensive,
 * idempotent enables the eMMC path needs. Differences from sharkle:
 *   - the ADI bus runs in 15-bit addressing mode (GSSI frame/cmd lengths +
 *     CTRL0 address-mode select),
 *   - the eMMC controller is gated on AP-APB (not AP-AHB),
 *   - the eMMC 1x/2x clocks have an extra gate in AON_APB,
 *   - the PMIC is an SC2730 (LDO and write-protect registers at different
 *     addresses).
 *
 * The ADI transfer primitives are shared (common/adi.c). All register facts are
 * from the sharkl5pro / SC2730 BSP headers (see soc.h); no BSP code is reused.
 */
#include "plat.h"
#include "emmc_regs.h"
#include "log.h"

/* ------------------------------------------------------------------ ADI */

void adi_init(void)
{
	uint32_t v;

	/* Enable + soft-reset the ADI controller (AON domain, APB_EB2/RST2). */
	setbits32(REG_AON_APB_EB2, BIT_ADI_EB);
	setbits32(REG_AON_APB_RST2, BIT_ADI_SOFT_RST);
	udelay(2);
	clrbits32(REG_AON_APB_RST2, BIT_ADI_SOFT_RST);

	/* Channel priorities -> 0, 2-line transfer mode. */
	writel(0, REG_ADI_CHNL_PRIL);
	writel(0, REG_ADI_CHNL_PRIH);
	setbits32(REG_ADI_GSSI_CFG1, ADI_START2LINE);

	/* 15-bit addressing mode: GSSI frame/command lengths + CTRL0 addr-sel. */
	v = readl(REG_ADI_GSSI_CFG0);
	v &= ~ADI_GSSI_CFG0_MASK;
	v |= ADI_GSSI_CFG0_15BIT;
	writel(v, REG_ADI_GSSI_CFG0);
	v = readl(REG_ADI_CTRL0);
	v &= ~(0x3u << REG_ADI_CTRL0_ADDR_SEL_SHIFT);
	v |= (ADI_ADDR_15BIT << REG_ADI_CTRL0_ADDR_SEL_SHIFT);
	writel(v, REG_ADI_CTRL0);
}

/* ADI bus up and PMIC power registers unlocked. usb_phy_init() is the first to
 * need the PMIC (vddusb33), plat_bringup() the second; do the work only once. */
static void pmic_open(void)
{
	static bool open;

	if (open)
		return;
	adi_init();
	adi_write(ANA_PWR_WR_PROT, PWR_WR_UNLOCK);
	open = true;
}

/* -------------------------------------------------------------- bring-up */

void plat_bringup(void)
{
	LOG("plat: bring-up (sharkl5pro, no DRAM)\n");

	/* 1) ADI bus to the PMIC. */
	pmic_open();
	LOG("plat: adi init done (15-bit)\n");

	/* 2) SC2730 PMIC: power up the eMMC core LDO. Enable = clear the
	 *    power-down bit. */
	adi_setclr(ANA_LDO_EMMCCORE_PD_REG, 0, BIT_LDO_EMMCCORE_PD);
	mdelay(10);
	LOG("plat: vddemmccore enabled (pd_reg=%p)\n",
	    (void *)ANA_LDO_EMMCCORE_PD_REG);

	/* 3) eMMC clock gate + controller soft reset + 2x source select.
	 *    sharkl5pro: the eMMC controller is gated on AP-APB, its 1x/2x
	 *    clocks in AON_APB (CGM_CLK_TOP_REG1). */
	setbits32(REG_AON_APB_CGM_CLK_TOP_REG1,
		  BIT_CGM_EMMC_1X_EN | BIT_CGM_EMMC_2X_EN);
	setbits32(REG_AP_APB_EB, BIT_AP_APB_EMMC_EB);
	/* Stop SDCLK before the module reset so the card sees no clock glitch. */
	if (EMMC->EMMC_CLK_CTRL & CLK_SD_EN) {
		EMMC->EMMC_CLK_CTRL &= ~CLK_SD_EN;
		mdelay(1);
	}
	setbits32(REG_AP_APB_RST, BIT_AP_APB_EMMC_SOFT_RST);
	mdelay(1);
	clrbits32(REG_AP_APB_RST, BIT_AP_APB_EMMC_SOFT_RST);
	writel(EMMC_CLK_SRC_384M, REG_AP_CLK_EMMC_2X);
	LOG("plat: emmc clocks enabled (384MHz 2x src)\n");
}

/* -------------------------------------------------------------- USB PHY */

void usb_phy_init(void)
{
	/* Bring up the sharkl5pro USB2 UTMI PHY exactly as the vendor FDL download
	 * agent does (u-boot musb-new/sharkl5pro_usb_phy.c), rather than trusting
	 * the state the BootROM left. Runs before usb_init() writes POWER/
	 * soft-connect, so the HS chirp starts from a known, reset PHY state. */

	/* 1) OTG functional clock: CGM_USB_SEL = 2 (verbatim usb_clk_config). */
	writel(CGM_USB_SEL_2, REG_AON_CLK_CORE_CGM_USB_CFG);

	/* 2) Enable the USB/UTMI clock and the USB analog block. */
	setbits32(REG_AON_APB_EB1, BIT_OTG_UTMI_EB | BIT_AON_APB_ANA_EB);
	mdelay(10);

	/* 3) PHY 3.3 V supply on. */
	pmic_open();
	adi_setclr(ANA_LDO_USB33_PD_REG, 0, BIT_LDO_USB33_PD);

	/* 4) PHY reference clocks on, isolation off, power switches on (the
	 *    kernel PHY driver's order). */
	setbits32(REG_AON_APB_CGM_REG1, BIT_CGM_OTG_REF_EN | BIT_CGM_DPHY_REF_EN);
	clrbits32(REG_USB20_ISO_SW, BIT_USB20_ISO_SW_EN);
	clrbits32(REG_USB20_BATTER_PLL, BIT_USB20_PS_PD_L | BIT_USB20_PS_PD_S);

	/* 5) Force VBUS valid so the PHY reports "attached" and pulls up D+ even
	 *    on a pure download link where VBUS sensing may not be wired. */
	setbits32(REG_AON_APB_OTG_PHY_TEST, BIT_OTG_VBUS_VALID_PHYREG);
	setbits32(REG_USB20_UTMI_CTL1, BIT_USB20_VBUSVLDEXT);

	/* 6) 16-bit UTMI datapath on both sides of the AON/ANLG boundary. */
	setbits32(REG_AON_APB_OTG_PHY_CTRL, BIT_UTMI_WIDTH_SEL);
	setbits32(REG_USB20_UTMI_CTL1, BIT_USB20_DATABUS16_8);

	/* 7) Pulse the UTMI + PHY soft resets for the 20 ms the kernel PHY driver
	 *    asks for, then release. */
	setbits32(REG_AON_APB_RST1,
		  BIT_OTG_PHY_SOFT_RST | BIT_OTG_UTMI_SOFT_RST);
	mdelay(20);
	clrbits32(REG_AON_APB_RST1,
		  BIT_OTG_PHY_SOFT_RST | BIT_OTG_UTMI_SOFT_RST);

	LOG("plat: usb phy HS-ready (sharkl5pro)\n");
}
