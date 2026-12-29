/*
 * SoC register facts for the UMS9230 (codename "qogirl6"/SharkL6, Unisoc
 * Tiger T606/T612/T616).
 *
 * Every address/bit here is a register *fact* taken from the UMS9230 + SC2730
 * BSP headers (u-boot15 arch-qogirl6 chip_qogirl6, SC2730 power headers, and
 * the vendor FDL download agent drivers/usb/musb-new/qogirl6_usb_phy.c). The
 * names and groupings are our own; no BSP code is reused. Selected by the
 * build (SOC=ums9230). The shared usb/emmc/uart drivers differ from the other
 * targets only in the values below; the bring-up sequence is in plat.c.
 *
 * Relationship to UMS512 (sharkl5pro): qogirl6 is the same software family
 * (SC2730 PMIC, 15-bit ADI, Mentor MUSB, SDHCI v40, eMMC gated on AP-APB, USB
 * PHY in ANLG_PHY_G2 + AON_APB OTG regs). Only the block base addresses and a
 * few offsets move. The USB PHY bring-up is byte-for-byte the sharkl5pro
 * sequence (qogirl6_usb_phy.c == sharkl5pro_usb_phy.c).
 */
#ifndef __SOC_UMS9230_H__
#define __SOC_UMS9230_H__

#include "common.h"

#define SOC_NAME "ums9230"

/* ---- iRAM layout (fallbacks; the Makefile -D from soc.mk wins) --------- *
 * CONFIRMED from the stock ums9230_6h10 firmware PAC (DOOGEE Note56X Pro): the
 * download XML's FDL1 "Base" is 0x65000800 (FDL2 = 0x9EFFFE00 in DRAM). The low
 * 0x800 of the SharkL6 AON public SRAM (0x6500_0000) is BootROM-reserved, so
 * the stock signed FDL1 loads at 0x65000800 and the BootROM stages any
 * downloaded image there; our header-less payload links/enters at this base.
 * Override per unit if needed (keep both sides equal):
 *   make SOC=ums9230 DA_LOAD_ADDRESS=0x...   and   unisoc-dl --soc ums9230 */
#ifndef DA_LOAD_ADDRESS
#define DA_LOAD_ADDRESS     0x65000800u
#endif
#ifndef DA_IRAM_END
#define DA_IRAM_END         0x65010000u
#endif
#ifndef DA_STACK_SIZE
#define DA_STACK_SIZE       0x1000u      /* 4 KiB (matches the hardware-proven sc9832e stack) */
#endif

/* ---- iRAM scratch / MMU ------------------------------------------------ *
 * As on ums512, the sc9832e low-iRAM-SDMA quirk is UNVERIFIED here, so the
 * eMMC staging buffer, EXT_CSD scratch and MMU page tables use ordinary
 * aligned .bss (DA_DMABUF_ADDR / DA_EXTCSD_ADDR / PGTABLE_*_ADDR left
 * undefined); mmu.c caches the 2 MiB iRAM block located from DA_LOAD_ADDRESS.
 * Note DA_LOAD_ADDRESS itself is still a placeholder (see above). */

/* ---- Controller bases (consumed by the shared drivers) ---------------- */
#define USB_BASE_ADDR       0x64900000u  /* SPRD_USB_BASE (Mentor MUSB regs) */
#define EMMC_BASE_ADDR      0x201D0000u  /* SPRD_AP_EMMC_BASE (SDHCI r8p0/v40) */

/* ---- UART1 console (SC8800X serial IP; shared uart.c uses these) ------- */
#define UART_BASE_ADDR      0x200B0000u  /* SPRD_AP_UART1_BASE               */
#define UART_APB_EB_REG     0x20000000u  /* REG_AP_APB_APB_EB (AP_APB base)  */
#define UART_APB_EB_BIT     BIT(15)      /* BIT_AP_APB_UART1_EB              */
#define UART_SRC_CLK_HZ     26000000u    /* ext-26m feeding the divisor      */

/* ---- Platform controller bases (used by plat.c bring-up) -------------- */
#define AON_APB_BASE        0x64000000u
#define AP_APB_BASE         0x20000000u
#define AP_CLK_BASE         0x20010000u

/* AON_APB enable/reset for the ADI (SPI-to-PMIC) controller.
 * ADI EB is in APB_EB2 (+0x08), ADI soft-reset in APB_RST2 (+0x14). */
#define REG_AON_APB_EB2     (AON_APB_BASE + 0x0008u)   /* 0x64000008 */
#define REG_AON_APB_RST2    (AON_APB_BASE + 0x0014u)   /* 0x64000014 */
#define BIT_ADI_EB          BIT(9)                      /* BIT_AON_APB_ADI_EB */
#define BIT_ADI_SOFT_RST    BIT(9)                      /* BIT_AON_APB_ADI_SOFT_RST */

/* AP-APB gate + soft reset for the eMMC controller (qogirl6: eMMC on APB) */
#define REG_AP_APB_EB       (AP_APB_BASE + 0x0000u)     /* 0x20000000 */
#define REG_AP_APB_RST      (AP_APB_BASE + 0x0004u)     /* 0x20000004 */
#define BIT_AP_APB_EMMC_EB        BIT(25)               /* 0x02000000 */
#define BIT_AP_APB_EMMC_SOFT_RST  BIT(19)               /* 0x00080000 */

/* eMMC 2x clock: source gate in AON_APB CGM_CLK_TOP_REG1, source mux in AP_CLK.
 * Mux field [2:0] selects sdio_parents[]; index 3 == twpll-384m. The AON gate
 * enables both the 1x and 2x eMMC clocks. */
#define REG_AON_APB_CGM_CLK_TOP_REG1 (AON_APB_BASE + 0x013Cu) /* 0x6400013C */
#define BIT_CGM_EMMC_1X_EN      BIT(8)
#define BIT_CGM_EMMC_2X_EN      BIT(9)
#define REG_AP_CLK_EMMC_2X  (AP_CLK_BASE + 0x0084u)     /* 0x20010084 */
#define EMMC_CLK_SRC_384M   0x3u                         /* sdio_parents[3] */

/* ---- ADI controller (SPI master to the PMIC) -------------------------- *
 * Same register IP/offsets as sharkl5pro; different base, 15-bit addressing.
 * Controller = SPRD_AON_ADI_MST_BASE; 15-bit slave window = +0x20000. */
#define ADI_CTRL_BASE       0x64200000u  /* SPRD_AON_ADI_MST_BASE (== MISC) */
#define ADI_SLAVE_BASE      0x64220000u  /* SPRD_ADISLAVE_PHYS (15-bit mode)  */
#define ADI_SLAVE_SIZE      (0x8000u + 0x1000u)

#define REG_ADI_CTRL0       (ADI_CTRL_BASE + 0x04u)
#define REG_ADI_CHNL_PRIL   (ADI_CTRL_BASE + 0x08u)
#define REG_ADI_CHNL_PRIH   (ADI_CTRL_BASE + 0x0Cu)
#define REG_ADI_RD_CMD      (ADI_CTRL_BASE + 0x28u)
#define REG_ADI_RD_DATA     (ADI_CTRL_BASE + 0x2Cu)
#define REG_ADI_FIFO_STS    (ADI_CTRL_BASE + 0x30u)
#define REG_ADI_GSSI_CFG0   (ADI_CTRL_BASE + 0x20u)
#define REG_ADI_GSSI_CFG1   (ADI_CTRL_BASE + 0x24u)

#define ADI_RD_BUSY         BIT(31)
#define ADI_RD_VALU_MASK    0xFFFFu
#define ADI_FIFO_FULL       BIT(11)
#define ADI_FIFO_EMPTY      BIT(10)
#define ADI_START2LINE      BIT(31)       /* GSSI_CFG1: 2-line mode */

/* 15-bit ADI mode config (ADI_15BIT_MODE): GSSI_CFG0 carries the frame length
 * (32-bit, mask 0x3f) and command length (16-bit, <<6 mask 0x1f); CTRL0[4:3]
 * selects the 15-bit address mode. */
#define ADI_GSSI_CFG0_15BIT ((0x20u) | (0x10u << 6))
#define ADI_GSSI_CFG0_MASK  ((0x3fu) | (0x1fu << 6))
#define REG_ADI_CTRL0_ADDR_SEL_SHIFT   3u
#define ADI_ADDR_15BIT      0x2u

/* ---- SC2730 PMIC global registers (ADI slave window) ------------------ *
 * ANA_GLB base = ADI slave + 0x1800. An LDO is powered by clearing its
 * power-down bit; the BSP unlocks the power registers first. */
#define ANA_GLB_BASE            (ADI_SLAVE_BASE + 0x1800u)  /* 0x64221800 */

#define ANA_LDO_EMMCCORE_REG0   (ANA_GLB_BASE + 0x01A0u)    /* 0x642219A0 */
#define ANA_LDO_EMMCCORE_REG1   (ANA_GLB_BASE + 0x01A4u)    /* voltage    */
#define ANA_LDO_EMMCCORE_PD_REG ANA_LDO_EMMCCORE_REG0
#define BIT_LDO_EMMCCORE_PD     BIT(0)    /* 1 = powered down; clear to enable */

#define ANA_LDO_USB33_PD_REG    (ANA_GLB_BASE + 0x01E8u)    /* vddusb33 (PHY) */
#define BIT_LDO_USB33_PD        BIT(0)    /* 1 = powered down */

#define ANA_PWR_WR_PROT         (ANA_GLB_BASE + 0x03D0u)
#define PWR_WR_UNLOCK           0x6e7fu   /* value that unlocks power regs */

/* ---- USB2 UTMI PHY (qogirl6: ANLG_PHY_G2 USB20 block + AON_APB OTG regs) *
 * usb_phy_init() is the vendor FDL download-agent bring-up (u-boot
 * musb-new/qogirl6_usb_phy.c, identical to sharkl5pro_usb_phy.c) plus the
 * reference clocks, isolation and power switches from the kernel's
 * phy-sprd-qogirl6.c, which the FDL inherits already set up. In short:
 * enable USB + analog, force VBUS-valid (AON OTG_PHY_TEST + UTMI_CTL1
 * VBUSVLDEXT), select the 16-bit UTMI datapath on both sides of the
 * AON/ANLG boundary, then pulse the UTMI + PHY soft resets. Offsets/bits are
 * from arch-qogirl6 anlg_phy_g2.h / aon_apb.h. NOTE: on qogirl6 the ANLG_PHY_G2
 * USB20 block sits at the start of G2, so UTMI_CTL1 is at +0x04 (not +0x58). */
#define ANLG_PHY_G2_BASE        0x64570000u
#define REG_USB20_UTMI_CTL1     (ANLG_PHY_G2_BASE + 0x04u)  /* 0x64570004 */
#define BIT_USB20_DATABUS16_8   BIT(28)   /* 1 = 16-bit UTMI (HS) datapath */
#define BIT_USB20_VBUSVLDEXT    BIT(16)   /* force vbus-valid (ext) in UTMI_CTL1 */
#define REG_USB20_BATTER_PLL    (ANLG_PHY_G2_BASE + 0x08u)  /* 0x64570008 */
#define BIT_USB20_PS_PD_S       BIT(4)    /* PHY power switches, 1 = off */
#define BIT_USB20_PS_PD_L       BIT(3)
#define REG_USB20_ISO_SW        (ANLG_PHY_G2_BASE + 0x1Cu)  /* 0x6457001C */
#define BIT_USB20_ISO_SW_EN     BIT(0)

/* AON_APB USB clock enable, VBUS-valid, 16-bit UTMI width, PHY soft resets. */
#define REG_AON_APB_EB1         (AON_APB_BASE + 0x0004u)    /* 0x64000004 */
#define BIT_OTG_UTMI_EB         BIT(8)    /* == BSP BIT_USB_EB (qogirl6) */
#define BIT_AON_APB_ANA_EB      BIT(12)
#define REG_AON_APB_RST1        (AON_APB_BASE + 0x0010u)    /* 0x64000010 */
#define BIT_OTG_PHY_SOFT_RST    BIT(9)
#define BIT_OTG_UTMI_SOFT_RST   BIT(8)
#define REG_AON_APB_OTG_PHY_TEST (AON_APB_BASE + 0x0204u)   /* 0x64000204 */
#define BIT_OTG_VBUS_VALID_PHYREG BIT(24)
#define REG_AON_APB_OTG_PHY_CTRL (AON_APB_BASE + 0x0208u)   /* 0x64000208 */
#define BIT_UTMI_WIDTH_SEL      BIT(30)   /* 1 = 16-bit UTMI at AON boundary */

/* PHY reference clock gates (kernel PHY driver, sprd_hsphy_init). */
#define REG_AON_APB_CGM_REG1    (AON_APB_BASE + 0x0138u)    /* 0x64000138 */
#define BIT_CGM_OTG_REF_EN      BIT(12)
#define BIT_CGM_DPHY_REF_EN     BIT(10)

#endif /* __SOC_UMS9230_H__ */
