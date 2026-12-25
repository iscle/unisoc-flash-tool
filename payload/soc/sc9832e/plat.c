/*
 * Platform bring-up for the SC9832E / SL8541E (sharkle), no DRAM.
 *
 * The payload is loaded and run by the BootROM, which has already configured
 * the PLLs (TWPLL feeds the USB and eMMC clocks the ROM used to download us)
 * and usually the PMIC. We do NOT re-run the PLL/clock-tree setup; we only
 * perform the defensive, idempotent enables the eMMC path needs:
 *   - ADI (SPI-to-PMIC) controller enable,
 *   - eMMC core LDO power-on via the SC2721 PMIC,
 *   - eMMC AHB clock gate + controller soft-reset,
 *   - eMMC 2x clock source select (twpll_384m).
 *
 * The ADI transfer primitives are shared (common/adi.c); only adi_init() and
 * the bring-up sequence are SoC-specific. All register facts are from the
 * SharkLE / SC2721 BSP headers (see soc.h); no BSP code is reused.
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

/* -------------------------------------------------------------- bring-up */

void plat_bringup(void)
{
	LOG("plat: bring-up (sharkle, no DRAM)\n");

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

	/* 3) eMMC clock gate + controller soft reset + 2x source select.
	 *    SharkLE: the eMMC controller is gated on AP-AHB. */
	setbits32(REG_AP_AHB_EB, BIT_AP_AHB_EMMC_EB);
	setbits32(REG_AP_AHB_RST, BIT_AP_AHB_EMMC_SOFT_RST);
	mdelay(1);
	clrbits32(REG_AP_AHB_RST, BIT_AP_AHB_EMMC_SOFT_RST);
	writel(EMMC_CLK_SRC_384M, REG_AP_CLK_EMMC_2X);
	LOG("plat: emmc clocks enabled (384MHz 2x src)\n");
}

/* -------------------------------------------------------------- USB PHY */

void usb_phy_init(void)
{
	/* Bring up the sharkle USB2 UTMI PHY exactly as the vendor FDL download
	 * agent does (u-boot musb-new/sharkle_usb_phy.c), rather than trusting the
	 * state the BootROM left. The controller is reset here before usb_init()
	 * writes POWER/soft-connect, so the HS chirp runs from a known PHY state. */

	/* Defensive pre-step: OTG clock on, PHY powered, isolation off. (The ROM
	 * usually did this already since it downloaded us over USB.) */
	setbits32(REG_AP_AHB_OTG_EB, BIT_AP_AHB_OTG_EB);
	clrbits32(REG_AON_APB_PWR_CTRL,
		  BIT_USB_PHY_PD_S | BIT_USB_PHY_PD_L | BIT_USB20_ISO_SW_EN);

	/* 1) Force VBUS valid so the PHY reports "attached" and pulls up D+ even
	 *    on a pure download link where VBUS sensing may not be wired. */
	setbits32(REG_AP_AHB_OTG_PHY_TEST,
		  BIT_OTG_VBUS_VALID_PHYREG | BIT_OTG_VBUS_VALID_EXT);

	/* 2) 8-bit UTMI datapath (sharkle PHY width: clear WIDTH_SEL + DATABUS16). */
	clrbits32(REG_AP_AHB_OTG_PHY_CTRL,
		  BIT_UTMI_WIDTH_SEL | BIT_USB2_DATABUS16_8);

	/* 3) Sampler select. */
	setbits32(REG_AP_AHB_OTG_CTRL1, BIT_OTG_SAMPLER_SEL);

	/* 4) Pulse the OTG core / UTMI / PHY soft resets, then release. */
	setbits32(REG_AP_AHB_RST,
		  BIT_AP_AHB_OTG_SOFT_RST | BIT_AP_AHB_OTG_UTMI_SOFT_RST |
		  BIT_AP_AHB_OTG_PHY_SOFT_RST);
	mdelay(5);
	clrbits32(REG_AP_AHB_RST,
		  BIT_AP_AHB_OTG_SOFT_RST | BIT_AP_AHB_OTG_UTMI_SOFT_RST |
		  BIT_AP_AHB_OTG_PHY_SOFT_RST);

	LOG("plat: usb phy HS-ready (sharkle, AP_AHB OTG)\n");
}
