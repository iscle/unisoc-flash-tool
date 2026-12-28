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
#include "emmc_regs.h"
#include "log.h"

/* ---------------------------------------------------------- CPU boost */
/*
 * The BootROM leaves the CA53 on twpll-512m, but in download mode TWPLL runs
 * slow so the core is only ~38 MHz -- and it runs cacheless, so every memcpy/
 * CRC byte costs ~10-cycle iRAM accesses and bulk transfers stall at ~0.85 MB/s.
 * The BSP runs the core from MPLL (SEL=3). MPLL lives in the analog G4 PHY,
 * which the DA must first make reachable (ANLG_EB/ANLG_APB_EB) and power up
 * (clear MPLL_PD in BOTH the AON_APB power reg and the analog-PHY-top reg).
 * We then program MPLL to a conservative 400 MHz (safe at the BootROM's core
 * voltage, ~10x the current clock), wait for lock, and switch. Lock is polled
 * with a timeout and SEL is only moved if it locked, so this can never wedge.
 * All register facts from the SharkLE BSP (aon_apb.h / anlg_phy_g4.h /
 * anlg_phy_top.h / ap_ahb.h); no BSP code reused.
 */
#define AON_APB_APB_EB2     0x402E00B0u   /* [11]=ANLG_EB [13]=ANLG_APB_EB    */
#define AON_APB_PWR_CTRL    0x402E0024u   /* [4]=MPLL_PD (system)             */
#define AON_APB_MPLL_CFG1   0x402E0044u   /* [21]=MPLL_LOCK_DONE (status)     */
#define ANLG_TOP_CTRL_1     0x403E000Cu   /* [0]=MPLL_PD (analog PHY)         */
#define G4_MPLL_CTRL0       0x403F0000u   /* [7:6]=IBIAS [2]=SDM_EN [0]=DIV_S */
#define G4_MPLL_CTRL1       0x403F0004u   /* [29:23]=NINT [22:0]=KINT         */
#define CA53_CKG_SEL_CFG    0x20E00054u   /* [2:0]=MCU clk sel (3=mpll)       */
#define MPLL_REFIN_MHZ      26u
#define CPU_BOOST_MHZ       988u   /* MPLL NINT=38; core = MPLL/4 ~= 247 MHz    */
#define CPU_MPLL_DIV        4u     /* fixed MPLL->CA53 divider (verified live)  */

static void plat_cpu_boost(void)
{
	uint32_t nint, kint, c0, rb_nint, real_mhz;
	int i, locked = 0;

	/* 1) make the analog PHY APB reachable. */
	setbits32((unsigned long)AON_APB_APB_EB2, (1u << 11) | (1u << 13));
	/* 2) power MPLL up: clear PD in both the AON power reg and the PHY top. */
	clrbits32((unsigned long)AON_APB_PWR_CTRL, (1u << 4));
	clrbits32((unsigned long)ANLG_TOP_CTRL_1, (1u << 0));
	udelay(50);

	/* 3) program MPLL = REFIN*(NINT + KINT/2^23). */
	nint = CPU_BOOST_MHZ / MPLL_REFIN_MHZ;
	kint = (uint32_t)(((uint64_t)(CPU_BOOST_MHZ - nint * MPLL_REFIN_MHZ)
			   << 23) / MPLL_REFIN_MHZ);
	c0 = readl((unsigned long)G4_MPLL_CTRL0);
	c0 |= (1u << 2) | (1u << 0);                               /* SDM_EN|DIV_S */
	c0 = (c0 & ~(3u << 6)) | (1u << 6);                        /* IBIAS=1      */
	writel(c0, (unsigned long)G4_MPLL_CTRL0);
	writel(((nint & 0x7Fu) << 23) | (kint & 0x7FFFFFu),
	       (unsigned long)G4_MPLL_CTRL1);

	/* 4) wait for lock (status in AON_APB_MPLL_CFG1[21]); ~2 ms cap. */
	for (i = 0; i < 2000; i++) {
		if (readl((unsigned long)AON_APB_MPLL_CFG1) & (1u << 21)) {
			locked = 1;
			break;
		}
		udelay(1);
	}

	/* 5) read the NINT that actually stuck and switch the core to MPLL ONLY
	 *    if it locked AND the resulting CORE clock (MPLL/4) lands in the
	 *    voltage-safe window. NINT=38 -> ~247 MHz is validated safe at the
	 *    BootROM's stock vddcpu; a failed reprogram (NINT still high => ~1 GHz)
	 *    computes out of range and leaves us on TWPLL rather than crash, so
	 *    this routine cannot wedge the device regardless of what stuck. */
	rb_nint  = (readl((unsigned long)G4_MPLL_CTRL1) >> 23) & 0x7Fu;
	real_mhz = (MPLL_REFIN_MHZ * rb_nint) / CPU_MPLL_DIV;

	if (locked && real_mhz >= 60u && real_mhz <= 300u) {
		writel(3u, (unsigned long)CA53_CKG_SEL_CFG);
		udelay(10);
		LOG("cpu: core -> MPLL/%u ~%u MHz (nint=%u)\n",
		    CPU_MPLL_DIV, real_mhz, rb_nint);
	} else {
		LOG("cpu: stay TWPLL (lock=%d core~%u MHz out of range)\n",
		    locked, real_mhz);
	}
}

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
	LOG("plat: bring-up (sharkle, no DRAM)\n");

	/* 1) ADI bus to the PMIC. */
	pmic_open();
	LOG("plat: adi init done\n");

	/* 2) PMIC: power up the eMMC core LDO (3.0 V). Enable = clear the
	 *    power-down bit. */
	adi_setclr(ANA_LDO_EMMCCORE_PD_REG, 0, BIT_LDO_EMMCCORE_PD);
	mdelay(10);
	LOG("plat: vddemmccore enabled (pd_reg=%p)\n",
	    (void *)ANA_LDO_EMMCCORE_PD_REG);

	/* 3) eMMC clock gate + controller soft reset + 2x source select.
	 *    SharkLE: the eMMC controller is gated on AP-AHB. */
	setbits32(REG_AP_AHB_EB, BIT_AP_AHB_EMMC_EB);
	/* Stop SDCLK before the module reset so the card sees no clock glitch. */
	if (EMMC->EMMC_CLK_CTRL & CLK_SD_EN) {
		EMMC->EMMC_CLK_CTRL &= ~CLK_SD_EN;
		mdelay(1);
	}
	setbits32(REG_AP_AHB_RST, BIT_AP_AHB_EMMC_SOFT_RST);
	mdelay(1);
	clrbits32(REG_AP_AHB_RST, BIT_AP_AHB_EMMC_SOFT_RST);
	writel(EMMC_CLK_SRC_384M, REG_AP_CLK_EMMC_2X);
	LOG("plat: emmc clocks enabled (384MHz 2x src)\n");

	/* 4) boost the CA53 from ~38 MHz (TWPLL) to 400 MHz (MPLL). Lock-safe. */
	plat_cpu_boost();
}

/* -------------------------------------------------------------- USB PHY */

void usb_phy_init(void)
{
	/* Bring up the sharkle USB2 UTMI PHY exactly as the vendor FDL download
	 * agent does (u-boot musb-new/sharkle_usb_phy.c), rather than trusting the
	 * state the BootROM left. The controller is reset here before usb_init()
	 * writes POWER/soft-connect, so the HS chirp runs from a known PHY state. */

	/* 1) OTG clock on. */
	setbits32(REG_AP_AHB_OTG_EB, BIT_AP_AHB_OTG_EB);
	mdelay(10);

	/* 2) PHY 3.3 V supply on. */
	pmic_open();
	adi_setclr(ANA_LDO_USB33_PD_REG, 0, BIT_LDO_USB33_PD);

	/* 3) PHY power switches on (L before S, as the kernel PHY driver does),
	 *    then isolation off. The PHY needs 2-3 ms before it takes register
	 *    writes. */
	clrbits32(REG_AON_APB_PWR_CTRL, BIT_USB_PHY_PD_L);
	clrbits32(REG_AON_APB_PWR_CTRL, BIT_USB_PHY_PD_S);
	clrbits32(REG_AON_APB_PWR_CTRL, BIT_USB20_ISO_SW_EN);
	mdelay(3);

	/* 4) Force VBUS valid so the PHY reports "attached" and pulls up D+ even
	 *    on a pure download link where VBUS sensing may not be wired. */
	setbits32(REG_AP_AHB_OTG_PHY_TEST,
		  BIT_OTG_VBUS_VALID_PHYREG | BIT_OTG_VBUS_VALID_EXT);

	/* 5) 8-bit UTMI datapath (sharkle PHY width: clear WIDTH_SEL + DATABUS16). */
	clrbits32(REG_AP_AHB_OTG_PHY_CTRL,
		  BIT_UTMI_WIDTH_SEL | BIT_USB2_DATABUS16_8);

	/* 6) Sampler select. */
	setbits32(REG_AP_AHB_OTG_CTRL1, BIT_OTG_SAMPLER_SEL);

	/* 7) Pulse the OTG core / UTMI / PHY soft resets for the 20 ms the kernel
	 *    PHY driver asks for, then release. */
	mdelay(3);
	setbits32(REG_AP_AHB_RST,
		  BIT_AP_AHB_OTG_SOFT_RST | BIT_AP_AHB_OTG_UTMI_SOFT_RST |
		  BIT_AP_AHB_OTG_PHY_SOFT_RST);
	mdelay(20);
	clrbits32(REG_AP_AHB_RST,
		  BIT_AP_AHB_OTG_SOFT_RST | BIT_AP_AHB_OTG_UTMI_SOFT_RST |
		  BIT_AP_AHB_OTG_PHY_SOFT_RST);

	LOG("plat: usb phy HS-ready (sharkle, AP_AHB OTG)\n");
}
