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
#define DA_IRAM_END         0x65012000u
#endif
#ifndef DA_STACK_SIZE
#define DA_STACK_SIZE       0x1000u      /* 4 KiB (matches the hardware-proven sc9832e stack) */
#endif

/* ---- iRAM scratch / MMU ------------------------------------------------ *
 * EXT_CSD scratch and the MMU page tables use ordinary aligned .bss
 * (DA_EXTCSD_ADDR / PGTABLE_*_ADDR left undefined); mmu.c caches the 2 MiB
 * iRAM block located from DA_LOAD_ADDRESS. The UFS path parks its (UFS-unused)
 * eMMC staging buffer at a fixed high address via DA_DMABUF_ADDR; the USB wire
 * frame (iobuf) stays in low .bss because USB DMA reaches only low iRAM -- see
 * "UFS DMA window + buffer placement" below, which also raises the per-frame
 * chunk for throughput. Note DA_LOAD_ADDRESS itself is still a placeholder. */

/* ---- Controller bases (consumed by the shared drivers) ---------------- */
#define USB_BASE_ADDR       0x64900000u  /* SPRD_USB_BASE (Mentor MUSB regs) */
#define EMMC_BASE_ADDR      0x201D0000u  /* SPRD_AP_EMMC_BASE (SDHCI r8p0/v40) */
#define UFS_BASE_ADDR       0x20200000u  /* SPRD_AP_UFS_BASE (UFSHCI)          */

/* Storage-type strap: BootROM/vendor select at AON_APB (0x6400002C), low 2
 * bits. ==3 -> eMMC (SDHCI @ EMMC_BASE_ADDR); otherwise UFS (UFSHCI @
 * UFS_BASE_ADDR). The DOOGEE Note56X Pro reference unit reads != 3 (UFS 3.1,
 * SK hynix). See [[ums9230-note56x-storage-is-ufs]]. */
#define BOOT_STORAGE_STRAP_REG  0x6400002Cu
#define BOOT_STORAGE_STRAP_EMMC 0x3u      /* (reg & 3) == 3 -> eMMC, else UFS */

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

/* ---- UFS controller glue + M-PHY (qogirl6) ---------------------------- *
 * Register facts for the UFSHCI controller's SoC glue: the AP-APB/AP-AHB/AON
 * clock + reset + isolation controls and the M-PHY analog block. The bring-up
 * SEQUENCE that consumes these lives in plat.c ufs_phy_init(); it is the stock
 * qogirl6 UFS SPL's PHY/controller bring-up (file offset ~0x0BAC), replayed
 * verbatim. DT register names are given in the comments. The UFSHCI register
 * block itself is UFS_BASE_ADDR (declared above); these are everything AROUND
 * it. All addresses confirmed against the on-device SPL; UNVERIFIED on hardware.
 *
 * AP-APB UFS enable + PHY/controller reset. 0x20000000 / 0x20000004 are the
 * shared AP-APB enable/reset registers (see the eMMC bits above); the UFS
 * controls are distinct bits of the same words, plus a dedicated enable at
 * +0x0C. DT: 0x2000000C ap_apb_ufs_en. */
#define REG_AP_APB_UFS_EN       (AP_APB_BASE + 0x000Cu)     /* 0x2000000C */
#define BIT_AP_APB_UFS_EN       BIT(0)
#define REG_AP_APB_UFS_PHY      (AP_APB_BASE + 0x0000u)     /* 0x20000000 */
#define BIT_UFS_PHY_RESET       BIT(4)       /* pulse: PHY reset            */
#define REG_AP_APB_UFS_RST      (AP_APB_BASE + 0x0004u)     /* 0x20000004 */
#define BIT_UFS_CTRL_RESET      BIT(24)      /* pulse: UFS controller reset */

/* AP-AHB UFS clock / refclk / low-power + isolation (block base 0x20400000).
 * DT: 0x20403124 ap_ahb_ufs_clk; 0x2040311C ufs_cb(bits1:0)/ufs_refclk_on(b0);
 * 0x20403104 ufs_lp(0x37<<24)/force_isolation(b27). */
#define UFS_AP_AHB_BASE         0x20400000u
#define REG_AP_AHB_UFS_CLK      (UFS_AP_AHB_BASE + 0x3124u) /* 0x20403124 */
#define BIT_AP_AHB_UFS_CLK      0x40u
#define REG_AP_AHB_UFS_CB       (UFS_AP_AHB_BASE + 0x311Cu) /* 0x2040311C */
#define BIT_UFS_CB              0x6u          /* ufs config-bus clock        */
#define BIT_UFS_REFCLK_ON       0x1u          /* M-PHY reference clock on     */
#define REG_AP_AHB_UFS_LP       (UFS_AP_AHB_BASE + 0x3104u) /* 0x20403104 */
#define BIT_UFS_LP              0x37000000u   /* low-power config            */
#define BIT_UFS_FORCE_ISOL      0x08000000u   /* clear: drop PHY isolation    */

/* AON_APB UFS enable (shares the AON_APB EB1 word at 0x64000004) + chip-version
 * strap. DT: 0x64000004 aon_apb_ufs_en(bits12:11). */
#define REG_AON_APB_UFS_EN      REG_AON_APB_EB1             /* 0x64000004 */
#define BIT_AON_APB_UFS_EN      (BIT(11) | BIT(12))         /* 0x1800     */
#define REG_AON_CHIP_VER        (AON_APB_BASE + 0x00F8u)    /* 0x640000F8 */
#define UFS_CHIP_VER_V1         0x1u          /* this unit; enables M-PHY trim */

/* UFS analog / M-PHY block (DT: ufs_analog_reg base 0x64560000). */
#define UFS_ANA_BASE            0x64560000u
#define REG_UFS_ANA_EN          (UFS_ANA_BASE + 0x0068u)    /* 0x64560068 */
#define BIT_UFS_ANA_EN          BIT(3)        /* clear-then-set enable pulse  */

/* FDL2-only high-speed M-PHY trim (a 12-bit swing/termination calibration the
 * low-speed path skips). The value is efuse-derived: on the DOOGEE Note56X Pro
 * reference unit, efuse block 45 = 0x72780A88 yields trim 0x8A8. We do not yet
 * have a clean-room runtime efuse read + derivation, so this is carried as the
 * known Note56X value -- UNIT-SPECIFIC; a different qogirl6 unit may need a
 * different trim (TODO: read efuse block 45 and derive at runtime). The vendor
 * FDL2 always applies it, so it is safe at the default low speed too. */
#define REG_UFS_ANA_HS_TRIM     (UFS_ANA_BASE + 0x0058u)    /* 0x64560058 */
#define MSK_UFS_ANA_HS_TRIM     0xFFFu
#define VAL_UFS_ANA_HS_TRIM     0x8A8u
/* Two M-PHY data lanes; lane1 = lane0 + 0x800. plat.c replays the SPL's
 * per-lane register writes at these offsets (vendor field names unknown, so
 * identified by offset; the operation is documented at each write site). */
#define UFS_MPHY_L0             (UFS_ANA_BASE + 0xC000u)    /* 0x6456C000 */
#define UFS_MPHY_L1             (UFS_ANA_BASE + 0xC800u)    /* 0x6456C800 */
#define UFS_MPHY_O_01C          0x01Cu
#define UFS_MPHY_O_048          0x048u   /* chip-v1 trim (lane0)             */
#define UFS_MPHY_O_04C          0x04Cu   /* chip-v1 trim (lane0)             */
#define UFS_MPHY_O_050          0x050u   /* lane0 only                       */
#define UFS_MPHY_O_088          0x088u
#define UFS_MPHY_O_08C          0x08Cu
#define UFS_MPHY_O_0C4          0x0C4u
#define UFS_MPHY_O_0CC          0x0CCu
#define UFS_MPHY_O_0F0          0x0F0u
#define UFS_MPHY_O_120          0x120u

/* M-PHY / UFS VCC supply rails on the SC2730 PMIC (ADI slave window). Each LDO
 * is enabled by CLEARING its power-down bit. vddemmccore (brought up in
 * plat_bringup) doubles as the UFS device VCC. These are the extra M-PHY rails
 * the UFS path needs on top of that. */
#define ANA_LDO_VDDGEN0_PD_REG  (ADI_SLAVE_BASE + 0x181Cu)  /* 0x6422181C */
#define BIT_LDO_VDDGEN0_PD      BIT(8)        /* vddgen0  (M-PHY)            */
#define BIT_LDO_AVDD18_PD       BIT(2)        /* avdd18   (same register)    */
#define ANA_LDO_AVDD12_PD_REG   (ADI_SLAVE_BASE + 0x194Cu)  /* 0x6422194C */
#define BIT_LDO_AVDD12_PD       BIT(0)        /* avdd12   (M-PHY)            */

/* ---- UFS DMA window + buffer placement -------------------------------- *
 * THREE DMA masters touch iRAM here with DIFFERENT reachable windows, each
 * learned on hardware:
 *
 *   - The UFS controller completes DESCRIPTORS into a LOW UNCACHED (Normal
 *     Non-Cacheable) window: the UTRD/UCD descriptor arenas and the UTMRD. Test
 *     #1 showed cached descriptors never saw the controller's completion
 *     writeback; mapping this window NC makes a writeback CPU-visible with no
 *     cache maintenance. This finicky coherency path is hardware-proven -- do
 *     NOT change it. Descriptor DMA is proven only for the low arena at
 *     0x65012000 (adopted by the reachability sweep). The UTMRD at 0x65016000
 *     is submitted but never exercised by a task-mgmt request, so nothing above
 *     the descriptor arena is a validated DMA aperture -- the earlier
 *     0x65017000 data placement raised a controller SYSTEM_BUS_FATAL on the
 *     first real data DMA because that region was never reached.
 *
 *   - The same controller DMAs BULK DATA into s_data. This is now CACHED (see
 *     UFS_DATA_CACHED): the throughput bottleneck was the CPU copying the data
 *     out of the uncached bounce at ~3 MB/s (mmu.c's uncached-iRAM penalty), so
 *     the data bounce lives CACHED at 0x65013000 -- the same low address the
 *     hardware-proven PR #1 uncached bounce used -- with explicit cache
 *     maintenance around each transfer (ufs.c). The
 *     DMA sees physical SRAM regardless of the CPU cache attribute; only the
 *     CPU-side copy/CRC speed changes. Unlike the descriptors, no completion
 *     writeback is interpreted from this buffer, so caching it is safe given
 *     maintenance (USB/eMMC prove cached+maintenance DMA works on this SoC).
 *
 *   - The MUSB USB engine DMAs the wire frame to/from iobuf (rxbuf/txbuf).
 *     HARDWARE FACT (regression on e74a3a2): putting iobuf in HIGH iRAM
 *     (0x65019000) made USB DMA silently fail -- the DA enumerated but HELLO
 *     never completed. USB DMA reaches only a LOW iRAM window (same class of
 *     quirk as the eMMC SDMA master). So iobuf MUST stay in low .bss, where USB
 *     has worked in every build; proto.c keeps it there and DA_IRAM_HARD_CEIL
 *     bounds iobuf + stack below the ceiling. DA_MAX_CHUNK is sized to fit.
 *
 * The eMMC staging buffer dmabuf is parked high, out of .bss, and is UNUSED on
 * this UFS unit (proto.c routes UFS data straight through iobuf, bouncing only
 * via s_data; the eMMC path that uses dmabuf is never taken here).
 *
 * Layout (one NC descriptor window with a CACHED data slice carved inside it;
 * park high; iobuf in low .bss):
 *   0x65012000  UFS_DMA_BASE     descriptor arena (UTRD/UCD/sense)              NC
 *   0x65013000  DA_UFS_DATA_ADDR UFS bulk-data bounce (8 KiB) when cached       WB
 *                                 (uncached in-arena bounce when CACHED=0)      NC
 *   0x65015000                   spare                                          NC
 *   0x65016000  UFS_UTMRD_ADDR   task-management list                           NC
 *   0x65017000  = DMA window end (UFS_DMA_BASE + UFS_DMA_SIZE)
 *   0x65019000  DA_DMABUF_ADDR   cached eMMC staging (parked, unused on UFS)    WB
 *   0x6501b000  .. free iRAM (proven backed to 0x65022000)
 * The cached data bounce sits at 0x65013000 -- exactly where the hardware-proven
 * (PR #1) uncached bounce lived, so the controller provably reaches it; mmu.c
 * carves those two pages WB while the rest of the window stays NC. The WB
 * mapping only changes CPU-side copy/CRC speed (the DMA sees physical SRAM).
 * ufs.c carries _Static_asserts guarding the window, data bounce and park. */
#define UFS_DMA_BASE            DA_IRAM_END               /* 0x65012000 */
#define UFS_DMA_SIZE            0x00005000u               /* 20 KiB UFS arena -> 0x65017000 */

/* UFS bulk-data bounce: CACHED + UFS-DMA-reachable (ufs.c does the maintenance).
 * Set UFS_DATA_CACHED 0 to fall back to an uncached in-arena bounce if the UFS
 * master turns out not to be cache-coherent-safe (data SHA mismatch on test). */
#define UFS_DATA_CACHED         1
#define DA_UFS_DATA_ADDR        0x65013000u               /* cached, 8 KiB, in-window proven-reachable -> 0x65015000 */
#define DA_DMABUF_ADDR          0x65019000u               /* cached eMMC staging (parked, unused on UFS) */

/* dmabuf (eMMC SDMA staging) is parked in the HIGH iRAM window above to free
 * low .bss for the UFS layout, but the eMMC SDMA master's reach there is
 * unproven on this SoC (USB DMA is a known failure at that window, and the
 * reference unit is UFS so eMMC was never hardware-tested). proto.c refuses
 * eMMC init while this is set, to avoid silent read/write corruption; clear it
 * once eMMC on ums9230 is verified (and give dmabuf a proven-reachable home). */
#define EMMC_SDMA_UNVERIFIED    1

/* Per-frame chunk + buffer sizing (override the config.h defaults; soc.h is
 * included before config.h applies its #ifndef fallbacks). iobuf lives in low
 * .bss (USB-DMA-reachable), so the chunk is capped by what fits below the
 * 0x65012000 ceiling with room for the stack: 16 KiB (2x the 8 KiB default).
 * Staging stays 8 KiB so s_data and the uncached window do not grow; do_read/
 * do_write loop over the chunk in 8 KiB stages. */
#define DA_MAX_CHUNK            0x4000u                   /* 16 KiB = 4 x 4 KiB blocks */
#define DA_MAX_FRAME            0x4040u                   /* HDR+io+16 KiB+CRC, 64-aligned */
#define DA_EMMC_STAGE           0x2000u                   /* 8 KiB per UFS SCSI transfer */

#endif /* __SOC_UMS9230_H__ */
