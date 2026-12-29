/*
 * Platform bring-up for the UMS9230 (qogirl6/SharkL6, Unisoc Tiger
 * T606/T612/T616), no DRAM.
 *
 * Same software family as UMS512 (sharkl5pro): the ADI bus runs in 15-bit
 * addressing mode, the eMMC controller is gated on AP-APB, and the PMIC is an
 * SC2730. The sequences are the same as on sharkl5pro; the bases and several
 * offsets (AP_CLK mux, ANLG_PHY_G2 USB block) are not.
 *
 * The ADI transfer primitives are shared (common/adi.c). All register facts are
 * from the qogirl6 / SC2730 BSP headers (see soc.h); no BSP code is reused.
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
	LOG("plat: bring-up (qogirl6, no DRAM)\n");

	/* 1) ADI bus to the PMIC. */
	pmic_open();
	LOG("plat: adi init done (15-bit)\n");

	/* 2) SC2730 PMIC: power up the eMMC core LDO. Enable = clear the
	 *    power-down bit. */
	adi_setclr(ANA_LDO_EMMCCORE_PD_REG, 0, BIT_LDO_EMMCCORE_PD);
	mdelay(10);
	LOG("plat: vddemmccore enabled (pd_reg=%p)\n",
	    (void *)ANA_LDO_EMMCCORE_PD_REG);

	/* 3) eMMC clock gate + controller soft reset + 2x source.
	 *    qogirl6: eMMC is gated on AP-APB; the 2x source clock has an AON gate
	 *    (CGM_CLK_TOP_REG1) and a mux in AP_CLK (sel 3 = twpll-384m). */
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
	/* Bring up the qogirl6 USB2 UTMI PHY exactly as the vendor FDL download
	 * agent does (u-boot musb-new/qogirl6_usb_phy.c), rather than trusting the
	 * state the BootROM left. Runs before usb_init() writes POWER/soft-connect,
	 * so the HS chirp starts from a known, reset PHY state. */

	/* 1) Enable the USB/UTMI clock and the USB analog block. */
	setbits32(REG_AON_APB_EB1, BIT_OTG_UTMI_EB | BIT_AON_APB_ANA_EB);
	mdelay(10);

	/* 2) PHY 3.3 V supply on. */
	pmic_open();
	adi_setclr(ANA_LDO_USB33_PD_REG, 0, BIT_LDO_USB33_PD);

	/* 3) PHY reference clocks on, isolation off, power switches on (the
	 *    kernel PHY driver's order). */
	setbits32(REG_AON_APB_CGM_REG1, BIT_CGM_OTG_REF_EN | BIT_CGM_DPHY_REF_EN);
	clrbits32(REG_USB20_ISO_SW, BIT_USB20_ISO_SW_EN);
	clrbits32(REG_USB20_BATTER_PLL, BIT_USB20_PS_PD_L | BIT_USB20_PS_PD_S);

	/* 4) Force VBUS valid so the PHY reports "attached" and pulls up D+ even
	 *    on a pure download link where VBUS sensing may not be wired. */
	setbits32(REG_AON_APB_OTG_PHY_TEST, BIT_OTG_VBUS_VALID_PHYREG);
	setbits32(REG_USB20_UTMI_CTL1, BIT_USB20_VBUSVLDEXT);

	/* 5) 16-bit UTMI datapath on both sides of the AON/ANLG boundary. */
	setbits32(REG_AON_APB_OTG_PHY_CTRL, BIT_UTMI_WIDTH_SEL);
	setbits32(REG_USB20_UTMI_CTL1, BIT_USB20_DATABUS16_8);

	/* 6) Pulse the UTMI + PHY soft resets for the 20 ms the kernel PHY driver
	 *    asks for, then release. */
	setbits32(REG_AON_APB_RST1,
		  BIT_OTG_PHY_SOFT_RST | BIT_OTG_UTMI_SOFT_RST);
	mdelay(20);
	clrbits32(REG_AON_APB_RST1,
		  BIT_OTG_PHY_SOFT_RST | BIT_OTG_UTMI_SOFT_RST);

	LOG("plat: usb phy HS-ready (qogirl6)\n");
}

/* -------------------------------------------------------------- UFS M-PHY */

/* Read-modify-write a 32-bit MMIO register: clear `mask`, set `val`. The M-PHY
 * config writes below must preserve the unrelated bits of each register. */
static void updbits32(uintptr_t a, uint32_t mask, uint32_t val)
{
	writel((readl(a) & ~mask) | val, a);
}

void ufs_phy_init(void)
{
	/*
	 * Bring up the UFS M-PHY + controller exactly as the stock qogirl6 UFS
	 * SPL does (file offset ~0x0BAC), replayed verbatim. There is no BSP code
	 * reuse; the register facts are in soc.h. This runs before ufs_init()
	 * touches the UFSHCI block, so HCE sees a powered, de-isolated PHY.
	 *
	 * Order matters for a PHY sequence, so the per-lane writes are issued in
	 * the SPL's exact order (register-major, lane0 then lane1) rather than
	 * folded into a loop that would reorder them.
	 */
	LOG("plat: ufs phy init begin\n");

	/* 1) M-PHY + VCC supply rails (SC2730, clear-to-enable). vddemmccore
	 *    doubles as the UFS device VCC; enable it here too so `init ufs`
	 *    works even without a preceding `init plat`. */
	pmic_open();
	adi_setclr(ANA_LDO_EMMCCORE_PD_REG, 0, BIT_LDO_EMMCCORE_PD);
	adi_setclr(ANA_LDO_VDDGEN0_PD_REG, 0,
		   BIT_LDO_VDDGEN0_PD | BIT_LDO_AVDD18_PD);
	adi_setclr(ANA_LDO_AVDD12_PD_REG, 0, BIT_LDO_AVDD12_PD);
	mdelay(1);

	/* 2) AP-APB UFS enable + PHY reset pulse. */
	clrbits32(REG_AP_APB_UFS_EN, BIT_AP_APB_UFS_EN);
	setbits32(REG_AP_APB_UFS_PHY, BIT_UFS_PHY_RESET);
	udelay(10);
	clrbits32(REG_AP_APB_UFS_PHY, BIT_UFS_PHY_RESET);
	setbits32(REG_AP_APB_UFS_EN, BIT_AP_APB_UFS_EN);

	/* 3) Clocks: AP-AHB UFS clock, AON UFS enable, config-bus clock. */
	setbits32(REG_AP_AHB_UFS_CLK, BIT_AP_AHB_UFS_CLK);
	setbits32(REG_AON_APB_UFS_EN, BIT_AON_APB_UFS_EN);
	setbits32(REG_AP_AHB_UFS_CB, BIT_UFS_CB);
	udelay(100);

	/* 4) Analog block enable pulse. */
	clrbits32(REG_UFS_ANA_EN, BIT_UFS_ANA_EN);
	mdelay(1);
	setbits32(REG_UFS_ANA_EN, BIT_UFS_ANA_EN);

	/* 5) Per-lane M-PHY configuration (lane1 = lane0 + 0x800). */
	setbits32(UFS_MPHY_L0 + UFS_MPHY_O_01C, 0x01000000u);
	setbits32(UFS_MPHY_L1 + UFS_MPHY_O_01C, 0x01000000u);
	setbits32(UFS_MPHY_L0 + UFS_MPHY_O_050, 0x30u);   /* lane0 only */
	setbits32(UFS_MPHY_L0 + UFS_MPHY_O_050, 0xC00u);
	updbits32(UFS_MPHY_L0 + UFS_MPHY_O_0C4, 0xFFFFFFu, 0x0C0C0Cu);
	updbits32(UFS_MPHY_L1 + UFS_MPHY_O_0C4, 0xFFFFFFu, 0x0C0C0Cu);
	updbits32(UFS_MPHY_L0 + UFS_MPHY_O_0CC, 0xFFFFFFu, 0x0D0D0Du);
	updbits32(UFS_MPHY_L1 + UFS_MPHY_O_0CC, 0xFFFFFFu, 0x0D0D0Du);
	setbits32(UFS_MPHY_L0 + UFS_MPHY_O_08C, 0x8000u);
	setbits32(UFS_MPHY_L1 + UFS_MPHY_O_08C, 0x8000u);
	setbits32(UFS_MPHY_L0 + UFS_MPHY_O_088, 0x20000u);
	setbits32(UFS_MPHY_L1 + UFS_MPHY_O_088, 0x20000u);
	updbits32(UFS_MPHY_L0 + UFS_MPHY_O_120, 0xFF00u, 0x4B00u);
	updbits32(UFS_MPHY_L1 + UFS_MPHY_O_120, 0xFF00u, 0x4B00u);
	updbits32(UFS_MPHY_L0 + UFS_MPHY_O_0F0, 0xFFFF0000u, 0x800000u);
	updbits32(UFS_MPHY_L1 + UFS_MPHY_O_0F0, 0xFFFF0000u, 0x800000u);

	/* 6) Switch from config-bus to reference clock, controller low-power
	 *    config, drop PHY isolation. */
	clrbits32(REG_AP_AHB_UFS_CB, BIT_UFS_CB);
	setbits32(REG_AP_AHB_UFS_CB, BIT_UFS_REFCLK_ON);
	setbits32(REG_AP_AHB_UFS_LP, BIT_UFS_LP);
	clrbits32(REG_AP_AHB_UFS_LP, BIT_UFS_FORCE_ISOL);

	/* 7) UFS controller reset pulse. */
	setbits32(REG_AP_APB_UFS_RST, BIT_UFS_CTRL_RESET);
	udelay(100);
	clrbits32(REG_AP_APB_UFS_RST, BIT_UFS_CTRL_RESET);
	udelay(10);

	/* 8) Chip-version-1 M-PHY trim (this unit reads chip version 1). */
	if (readl(REG_AON_CHIP_VER) == UFS_CHIP_VER_V1) {
		updbits32(UFS_MPHY_L0 + UFS_MPHY_O_048, 0xFF0000u, 0xD80000u);
		setbits32(UFS_MPHY_L0 + UFS_MPHY_O_04C, 0x2000u);
		LOG("plat: ufs mphy chip-v1 trim applied\n");
	}

	/* 9) FDL2-only HS M-PHY trim. The proven low-speed path ran without it,
	 *    but the high-speed power-mode switch needs the efuse-derived analog
	 *    calibration, so apply it here (before link startup, like the vendor
	 *    FDL2) so a later HS gear change has valid PHY settings. See
	 *    REG_UFS_ANA_HS_TRIM: this is the Note56X efuse value and is
	 *    unit-specific. Harmless at the default low speed. */
	updbits32(REG_UFS_ANA_HS_TRIM, MSK_UFS_ANA_HS_TRIM, VAL_UFS_ANA_HS_TRIM);
	LOG("plat: ufs mphy hs trim=%03x applied\n", VAL_UFS_ANA_HS_TRIM);

	LOG("plat: ufs phy init done\n");
}
