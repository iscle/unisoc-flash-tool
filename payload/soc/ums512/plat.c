/*
 * Platform bring-up for the UMS512 (sharkl5pro, Unisoc Tiger T610/T618), no DRAM.
 *
 * Like the sharkle target, the payload is loaded and run by the BootROM, which
 * has configured the PLLs and usually the PMIC. We perform only the defensive,
 * idempotent enables the eMMC path needs. Differences from sharkle:
 *   - the ADI bus runs in 15-bit addressing mode (GSSI frame/cmd lengths +
 *     CTRL0 address-mode select),
 *   - the eMMC controller is gated on AP-APB (not AP-AHB),
 *   - the PMIC is an SC2730 (vddemmccore LDO at a different address; no power
 *     write-protect unlock needed for the LDO power-down bit).
 *
 * The ADI transfer primitives are shared (common/adi.c). All register facts are
 * from the sharkl5pro / SC2730 BSP headers (see soc.h); no BSP code is reused.
 */
#include "plat.h"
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
	writel(ADI_GSSI_CFG0_15BIT, REG_ADI_GSSI_CFG0);
	v = readl(REG_ADI_CTRL0);
	v &= ~(0x3u << REG_ADI_CTRL0_ADDR_SEL_SHIFT);
	v |= (ADI_ADDR_15BIT << REG_ADI_CTRL0_ADDR_SEL_SHIFT);
	writel(v, REG_ADI_CTRL0);
}

/* -------------------------------------------------------------- bring-up */

void plat_bringup(void)
{
	LOG("plat: bring-up (sharkl5pro, no DRAM)\n");

	/* 1) ADI bus to the PMIC. */
	adi_init();
	LOG("plat: adi init done (15-bit)\n");

	/* 2) SC2730 PMIC: power up the eMMC core LDO. Enable = clear the
	 *    power-down bit; LDO PD bits are not write-protected (unlike DCDC). */
	adi_setclr(ANA_LDO_EMMCCORE_PD_REG, 0, BIT_LDO_EMMCCORE_PD);
	mdelay(10);
	LOG("plat: vddemmccore enabled (pd_reg=%p)\n",
	    (void *)ANA_LDO_EMMCCORE_PD_REG);

	/* 3) eMMC clock gate + controller soft reset + 2x source select.
	 *    sharkl5pro: the eMMC controller is gated on AP-APB. */
	setbits32(REG_AP_APB_EB, BIT_AP_APB_EMMC_EB);
	setbits32(REG_AP_APB_RST, BIT_AP_APB_EMMC_SOFT_RST);
	mdelay(1);
	clrbits32(REG_AP_APB_RST, BIT_AP_APB_EMMC_SOFT_RST);
	writel(EMMC_CLK_SRC_384M, REG_AP_CLK_EMMC_2X);
	LOG("plat: emmc clocks enabled (384MHz 2x src)\n");
}

/* -------------------------------------------------------------- USB PHY */

void usb_phy_init(void)
{
	uint32_t v;

	/* Put the sharkl5pro USB2 UTMI PHY into a high-speed-ready state. As on
	 * sharkle these are idempotent state writes; the analog power-up sequence
	 * is left to the BootROM. The functional-clock mux write (step 1) and the
	 * UTMI clock enable (step 2) are the only USB bring-up the BSP itself
	 * executes (usb_clk_config() + the firewall OTG_UTMI_EB set). */

	/* 1) OTG functional clock: CGM_USB_SEL = 2 (verbatim usb_clk_config). */
	writel(CGM_USB_SEL_2, REG_AON_CLK_CORE_CGM_USB_CFG);

	/* 2) UTMI clock enable. */
	setbits32(REG_AON_APB_EB1, BIT_OTG_UTMI_EB);

	/* 3) 16-bit UTMI width at the AON/controller boundary. */
	setbits32(REG_AON_APB_OTG_PHY_CTRL, BIT_UTMI_WIDTH_SEL);

	/* 4) PHY isolation off. */
	clrbits32(REG_USB20_ISO_SW, BIT_USB20_ISO_SW_EN);

	/* 5) 16-bit UTMI datapath, PORN high, out of reset, not suspended. */
	v = readl(REG_USB20_UTMI_CTL1);
	v |= BIT_USB20_DATABUS16_8 | BIT_USB20_PORN | BIT_USB20_SUSPENDM;
	v &= ~BIT_USB20_RESET;
	writel(v, REG_USB20_UTMI_CTL1);

	LOG("plat: usb phy HS-ready (sharkl5pro)\n");
}
