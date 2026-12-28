/*
 * SoC register facts for the UMS512 (codename "sharkl5pro", Unisoc Tiger
 * T610/T618).
 *
 * Every address/bit here is a register *fact* taken from the UMS512 + SC2730
 * BSP headers (arch-sharkl5pro chip_sharkl5pro, SC2730 power headers). The
 * names and groupings are our own; no BSP code is reused. Selected by the
 * build (SOC=ums512). The shared usb/emmc/uart drivers differ from the sc9832e
 * target only in the values below; the bring-up sequence is in plat.c.
 *
 * Key differences vs SC9832E (sharkle): USB and eMMC bases moved; the eMMC
 * controller is gated on AP-APB (not AP-AHB); the ADI controller/PMIC moved and
 * the ADI bus runs in 15-bit addressing mode; the PMIC is an SC2730.
 */
#ifndef __SOC_UMS512_H__
#define __SOC_UMS512_H__

#include "common.h"

#define SOC_NAME "ums512"

/* ---- iRAM layout (fallbacks; the Makefile -D from soc.mk wins) --------- *
 * iRAM base is 0x5000_0000 (same family as sharkle; INTER_RAM_BEGIN in the BSP
 * = 0x5000_3000). The vendor FDL1 links at 0x5000_5700 with a 0x6000 download
 * budget, but reserves 0x3000 of ROM scratch at the bottom exactly like
 * sharkle, so we use the same geometry: load at 0x5000_3000. The iRAM top is
 * the one value to confirm on real hardware; T610/T618 iRAM is >= 64 KiB in
 * practice, so 0x5001_0000 is a conservative ceiling. Override with
 * `make SOC=ums512 DA_IRAM_END=0x...` if a unit differs. */
#ifndef DA_LOAD_ADDRESS
#define DA_LOAD_ADDRESS     0x50003000u
#endif
#ifndef DA_IRAM_END
#define DA_IRAM_END         0x50010000u
#endif
#ifndef DA_STACK_SIZE
#define DA_STACK_SIZE       0x1000u      /* 4 KiB (matches the hardware-proven sc9832e stack) */
#endif

/* ---- iRAM scratch / MMU ------------------------------------------------ *
 * Unlike sc9832e, this target does NOT pin the eMMC staging buffer, the
 * EXT_CSD scratch or the MMU page tables at fixed low addresses: the sc9832e
 * "SDMA reaches only low iRAM" quirk is a hardware finding for that chip and is
 * UNVERIFIED here. The shared code therefore falls back to ordinary aligned
 * .bss buffers (DA_DMABUF_ADDR / DA_EXTCSD_ADDR / PGTABLE_*_ADDR left
 * undefined), and mmu.c caches the 2 MiB iRAM block located from
 * DA_LOAD_ADDRESS. If a unit turns out to share the quirk, define those macros
 * here with addresses inside the reachable window. */

/* ---- Controller bases (consumed by the shared drivers) ---------------- */
#define USB_BASE_ADDR       0x5FFF0000u  /* SPRD_USB_REG_PHYS (Mentor MUSB) */
#define EMMC_BASE_ADDR      0x71400000u  /* SPRD_EMMC_PHYS (SDHCI r8p0/v40) */

/* ---- UART1 console (SC8800X serial IP; shared uart.c uses these) ------- */
#define UART_BASE_ADDR      0x70100000u  /* SPRD_UART1_PHYS (ARM_UART1_BASE) */
#define UART_APB_EB_REG     0x71000000u  /* REG_AP_APB_APB_EB (AP_APB base)  */
#define UART_APB_EB_BIT     BIT(15)      /* BIT_AP_APB_UART1_EB              */
#define UART_SRC_CLK_HZ     26000000u    /* ARM_APB_CLK feeding the divisor  */

/* ---- Platform controller bases (used by plat.c bring-up) -------------- */
#define AON_APB_BASE        0x327D0000u
#define AP_APB_BASE         0x71000000u
#define AP_CLK_CORE_BASE    0x20200000u

/* AON_APB enable/reset for the ADI (SPI-to-PMIC) controller.
 * ADI EB is in APB_EB2 (+0x08), ADI soft-reset in APB_RST2 (+0x14). */
#define REG_AON_APB_EB2     (AON_APB_BASE + 0x0008u)   /* 0x327D0008 */
#define REG_AON_APB_RST2    (AON_APB_BASE + 0x0014u)   /* 0x327D0014 */
#define BIT_ADI_EB          BIT(9)                      /* BIT_AON_APB_ADI_EB */
#define BIT_ADI_SOFT_RST    BIT(9)                      /* BIT_AON_APB_ADI_SOFT_RST */

/* AP-APB gate + soft reset for the eMMC controller (sharkl5pro: eMMC on APB) */
#define REG_AP_APB_EB       (AP_APB_BASE + 0x0000u)     /* 0x71000000 */
#define REG_AP_APB_RST      (AP_APB_BASE + 0x0004u)     /* 0x71000004 */
#define BIT_AP_APB_EMMC_EB        BIT(25)               /* 0x02000000 */
#define BIT_AP_APB_EMMC_SOFT_RST  BIT(19)               /* 0x00080000 */

/* AP clock-core: eMMC 2x clock source select (0x3 = 384 MHz source) */
#define REG_AP_CLK_EMMC_2X  (AP_CLK_CORE_BASE + 0x0090u) /* 0x20200090 */
#define REG_AP_CLK_EMMC_1X  (AP_CLK_CORE_BASE + 0x0094u)
#define EMMC_CLK_SRC_384M   0x3u

/* AON gates for the eMMC 1x and 2x clocks. */
#define REG_AON_APB_CGM_CLK_TOP_REG1 (AON_APB_BASE + 0x013Cu) /* 0x327D013C */
#define BIT_CGM_EMMC_1X_EN      BIT(8)
#define BIT_CGM_EMMC_2X_EN      BIT(9)

/* ---- ADI controller (SPI master to the PMIC) -------------------------- *
 * Same register IP/offsets as sharkle; different base, and 15-bit addressing. */
#define ADI_CTRL_BASE       0x32100000u  /* SPRD_ADI_PHYS (== SPRD_MISC_PHYS) */
#define ADI_SLAVE_BASE      0x32120000u  /* SPRD_ADISLAVE_PHYS (15-bit mode)  */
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

/* 15-bit ADI mode config (sharkl5pro, ADI_15BIT_MODE): GSSI_CFG0 carries the
 * frame length (32-bit, mask 0x3f) and command length (16-bit, <<6 mask 0x1f);
 * CTRL0[4:3] selects the 15-bit address mode. */
#define ADI_GSSI_CFG0_15BIT ((0x20u) | (0x10u << 6))
#define ADI_GSSI_CFG0_MASK  ((0x3fu) | (0x1fu << 6))
#define REG_ADI_CTRL0_ADDR_SEL_SHIFT   3u
#define ADI_ADDR_15BIT      0x2u

/* ---- SC2730 PMIC global registers (ADI slave window) ------------------ *
 * ANA_GLB base = ADI slave + 0x1800. An LDO is powered by clearing its
 * power-down bit; the BSP unlocks the power registers first. */
#define ANA_GLB_BASE            (ADI_SLAVE_BASE + 0x1800u)  /* 0x32121800 */

#define ANA_LDO_EMMCCORE_REG0   (ANA_GLB_BASE + 0x01A0u)    /* 0x321219A0 */
#define ANA_LDO_EMMCCORE_REG1   (ANA_GLB_BASE + 0x01A4u)    /* voltage    */
#define ANA_LDO_EMMCCORE_PD_REG ANA_LDO_EMMCCORE_REG0
#define BIT_LDO_EMMCCORE_PD     BIT(0)    /* 1 = powered down; clear to enable */

#define ANA_LDO_USB33_PD_REG    (ANA_GLB_BASE + 0x01E8u)    /* vddusb33 (PHY) */
#define BIT_LDO_USB33_PD        BIT(0)    /* 1 = powered down */

#define ANA_PWR_WR_PROT         (ANA_GLB_BASE + 0x03D0u)
#define PWR_WR_UNLOCK           0x6e7fu   /* value that unlocks power regs */

/* ---- USB2 UTMI PHY (sharkl5pro: ANLG_PHY_G2 USB20 block + AON control) - *
 * usb_phy_init() is the vendor FDL download-agent bring-up (u-boot
 * musb-new/sharkl5pro_usb_phy.c) plus the reference clocks, isolation and power
 * switches from the kernel's phy-sprd-sharkl5.c, which the FDL inherits already
 * set up. In short: enable the USB + analog blocks, force
 * VBUS-valid (AON OTG_PHY_TEST + UTMI_CTL1 VBUSVLDEXT), select the 16-bit
 * UTMI datapath on both sides of the AON/ANLG boundary, then pulse the
 * UTMI + PHY soft resets. All offsets/bits are from arch-sharkl5pro
 * anlg_phy_g2.h / aon_apb.h. */
#define ANLG_PHY_G2_BASE        0x323B0000u
#define REG_USB20_UTMI_CTL1     (ANLG_PHY_G2_BASE + 0x58u)  /* 0x323B0058 */
#define REG_USB20_UTMI_CTL2     (ANLG_PHY_G2_BASE + 0x60u)
#define REG_USB20_BATTER_PLL    (ANLG_PHY_G2_BASE + 0x5Cu)
#define REG_USB20_ISO_SW        (ANLG_PHY_G2_BASE + 0x70u)  /* 0x323B0070 */
#define BIT_USB20_DATABUS16_8   BIT(28)   /* 1 = 16-bit UTMI (HS) datapath */
#define BIT_USB20_VBUSVLDEXT    BIT(16)   /* force vbus-valid (ext) in UTMI_CTL1 */
#define BIT_USB20_SUSPENDM      BIT(27)
#define BIT_USB20_PORN          BIT(26)   /* power-on reset (drive high)   */
#define BIT_USB20_RESET         BIT(25)
#define BIT_USB20_ISO_SW_EN     BIT(0)    /* in REG_USB20_ISO_SW           */
#define BIT_USB20_PS_PD_S       BIT(4)    /* in REG_USB20_BATTER_PLL: PHY  */
#define BIT_USB20_PS_PD_L       BIT(3)    /*   power switches, 1 = off     */

/* USB OTG functional clock mux (exactly what usb_clk_config() writes). */
#define AON_CLK_CORE_BASE       0x32080200u
#define REG_AON_CLK_CORE_CGM_USB_CFG  (AON_CLK_CORE_BASE + 0x0110u) /* 0x32080310 */
#define CGM_USB_SEL_2           0x2u

/* AON_APB USB clock enable, VBUS-valid, 16-bit UTMI width, PHY soft resets. */
#define REG_AON_APB_EB1         (AON_APB_BASE + 0x0004u)    /* 0x327D0004 */
#define BIT_OTG_UTMI_EB         BIT(8)    /* == BSP BIT_USB_EB (sharkl5pro) */
#define BIT_AON_APB_ANA_EB      BIT(12)
#define REG_AON_APB_RST1        (AON_APB_BASE + 0x0010u)    /* 0x327D0010 */
#define BIT_OTG_PHY_SOFT_RST    BIT(9)
#define BIT_OTG_UTMI_SOFT_RST   BIT(8)
#define REG_AON_APB_OTG_PHY_TEST (AON_APB_BASE + 0x0204u)   /* 0x327D0204 */
#define BIT_OTG_VBUS_VALID_PHYREG BIT(24)
#define REG_AON_APB_OTG_PHY_CTRL (AON_APB_BASE + 0x0208u)   /* 0x327D0208 */
#define BIT_UTMI_WIDTH_SEL      BIT(30)   /* 1 = 16-bit UTMI at AON boundary */

/* PHY reference clock gates (kernel PHY driver, sprd_hsphy_init). */
#define REG_AON_APB_CGM_REG1    (AON_APB_BASE + 0x0138u)    /* 0x327D0138 */
#define BIT_CGM_OTG_REF_EN      BIT(12)
#define BIT_CGM_DPHY_REF_EN     BIT(10)

#endif /* __SOC_UMS512_H__ */
