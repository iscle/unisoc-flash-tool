/*
 * SoC register facts for the SC9832E / SL8541E (codename "sharkle", SharkLE).
 *
 * Every address/bit here is a register *fact* taken from the SC9832E + SC2721
 * BSP headers (arch-sharkle chip_sharkle, and the SC2721 power headers). The
 * names and groupings are our own; no BSP code is reused. This header is
 * selected by the build (SOC=sc9832e) and is the ONLY file that differs from
 * the ums512 target for the shared usb/emmc/uart drivers.
 */
#ifndef __SOC_SC9832E_H__
#define __SOC_SC9832E_H__

#include "common.h"

#define SOC_NAME "sc9832e"

/* ---- iRAM layout (fallbacks; the Makefile -D from soc.mk wins) --------- *
 * HARDWARE-VERIFIED. The on-chip iRAM is LOW-based here: the BootROM downloads
 * and executes the first stage at 0x5000 (the stock FDL1 base in the firmware
 * XML; the saved-LR exec slot is at 0x4f18, just below). 0x5000_0000 is NOT
 * RAM -- it is the CryptoCell secure peripheral (CRYPTOCELL_SECURE_BASE) and
 * reading it faults the CPU; an earlier guess that iRAM lived at 0x5000_3000
 * was wrong and the payload never ran there. The stock 38.5 KB FDL1 proves at
 * least 0x5000..0xE664 is usable; the top is conservatively 0x10000. */
#ifndef DA_LOAD_ADDRESS
#define DA_LOAD_ADDRESS     0x5000u
#endif
#ifndef DA_IRAM_END
#define DA_IRAM_END         0x10000u
#endif
#ifndef DA_STACK_SIZE
#define DA_STACK_SIZE       0x1000u      /* 4 KiB (shallow calls; frees iRAM for the 18 KiB frame buffer) */
#endif

/* ---- Protocol / DMA buffer sizes (SoC-specific override) -------------- *
 * iRAM top probed on hardware as 0x10000 (RAM verified up to 0xFE00). Throughput
 * is per-byte bound (the dmabuf->txbuf copy + CRC run over iRAM), NOT round-trip
 * bound -- bigger USB chunks did not help, so the chunk is kept small and equal
 * to the eMMC staging size: one SDMA read then one copy per chunk, no extra iRAM
 * for a large frame buffer. The freed iRAM holds the MMU page tables, and the
 * D-cache (mmu_enable) is what actually lifts the per-byte path. The eMMC SDMA
 * master reaches only the LOW window (0x1000..0x4FFF) and must not cross a 16 KiB
 * SDMA boundary; an 8 KiB dmabuf (0x1000..0x3000) stays clear of both the
 * boundary at 0x4000 and the page tables at 0x3000. */
#ifndef DA_MAX_CHUNK
#define DA_MAX_CHUNK        0x2000u      /* 8 KiB = 16 eMMC blocks (== staging) */
#endif
#ifndef DA_MAX_FRAME
#define DA_MAX_FRAME        0x2040u      /* header + da_io_t + chunk + CRC32 */
#endif
#ifndef DA_EMMC_STAGE
#define DA_EMMC_STAGE       0x2000u      /* 8 KiB per eMMC SDMA read from the low
                                          * dmabuf (0x1000..0x3000): stays well
                                          * inside the 16 KiB boundary at 0x4000
                                          * (the proven-safe transfer size) */
#endif

/* ---- iRAM scratch layout (free low window, below the payload at 0x5000) ---- *
 * HARDWARE-VERIFIED quirk: the eMMC SDMA master only reaches iRAM below 0x5000,
 * so the block staging buffer (dmabuf) and the EXT_CSD scratch MUST be pinned
 * in this window; a buffer at 0x5000+ completes with Transfer Complete but
 * moves no data. The MMU page tables are read by the CPU table walker (not
 * DMA), but also live here because the window is otherwise free. Layout:
 *   0x1000..0x3000  dmabuf      (8 KiB, DA_EMMC_STAGE)
 *   0x3000..0x4000  L2 table    (512 * 8 = 4 KiB)
 *   0x4000..0x4200  EXT_CSD     (512 B)
 *   0x4200..0x4220  L1 table    (4 * 8 = 32 B)
 * Defining DA_DMABUF_ADDR / DA_EXTCSD_ADDR / PGTABLE_*_ADDR pins each buffer;
 * a SoC that leaves them undefined gets ordinary .bss buffers instead. */
#define DA_DMABUF_ADDR      0x1000u
#define PGTABLE_L2_ADDR     0x3000u
#define DA_EXTCSD_ADDR      0x4000u
#define PGTABLE_L1_ADDR     0x4200u

/* ---- Controller bases (consumed by the shared drivers) ---------------- */
#define USB_BASE_ADDR       0x20200000u  /* SPRD_USB_OTG_PHYS (Mentor MUSB) */
#define EMMC_BASE_ADDR      0x20600000u  /* SPRD_EMMC_PHYS (SDHCI v40)      */

/* ---- UART1 console (SC8800X serial IP; shared uart.c uses these) ------- */
#define UART_BASE_ADDR      0x70100000u  /* SPRD_UART1_PHYS (ARM_UART1_BASE) */
#define UART_APB_EB_REG     0x71300000u  /* REG_AP_APB_APB_EB (AP_APB base)  */
#define UART_APB_EB_BIT     BIT(14)      /* BIT_AP_APB_UART1_EB              */
#define UART_SRC_CLK_HZ     26000000u    /* ARM_APB_CLK feeding the divisor  */

/* ---- Platform controller bases (used by plat.c bring-up) -------------- */
#define AON_APB_BASE        0x402E0000u
#define AP_AHB_BASE         0x20E00000u
#define AP_APB_BASE         0x71300000u
#define AP_CLK_CORE_BASE    0x21500000u

/* AON_APB enable/reset for the ADI (SPI-to-PMIC) controller */
#define REG_AON_APB_EB0     (AON_APB_BASE + 0x0000u)
#define REG_AON_APB_RST0    (AON_APB_BASE + 0x0008u)
#define BIT_ADI_EB          BIT(16)
#define BIT_ADI_SOFT_RST    BIT(17)

/* AP-AHB gate + soft reset for the eMMC controller (SharkLE: eMMC is on AHB) */
#define REG_AP_AHB_EB       (AP_AHB_BASE + 0x0000u)
#define REG_AP_AHB_RST      (AP_AHB_BASE + 0x0004u)
#define BIT_AP_AHB_EMMC_EB        BIT(11)
#define BIT_AP_AHB_EMMC_SOFT_RST  BIT(14)

/* AP clock-core: eMMC 2x clock source select (0x3 = twpll_384m) */
#define REG_AP_CLK_EMMC_2X  (AP_CLK_CORE_BASE + 0x0090u)
#define REG_AP_CLK_EMMC_1X  (AP_CLK_CORE_BASE + 0x0094u)
#define EMMC_CLK_SRC_384M   0x3u

/* ---- ADI controller (SPI master to the PMIC) -------------------------- */
#define ADI_CTRL_BASE       0x40380000u  /* SPRD_ADI_PHYS  */
#define ADI_SLAVE_BASE      0x40388000u  /* SPRD_ADISLAVE_PHYS */
#define ADI_SLAVE_SIZE      (0x8000u + 0x1000u)

#define REG_ADI_CTRL0       (ADI_CTRL_BASE + 0x04u)
#define REG_ADI_CHNL_PRIL   (ADI_CTRL_BASE + 0x08u)
#define REG_ADI_CHNL_PRIH   (ADI_CTRL_BASE + 0x0Cu)
#define REG_ADI_RD_CMD      (ADI_CTRL_BASE + 0x28u)
#define REG_ADI_RD_DATA     (ADI_CTRL_BASE + 0x2Cu)
#define REG_ADI_FIFO_STS    (ADI_CTRL_BASE + 0x30u)
#define REG_ADI_GSSI_CFG0   (ADI_CTRL_BASE + 0x20u)
#define REG_ADI_GSSI_CFG1   (ADI_CTRL_BASE + 0x24u)

#define ADI_RD_BUSY         BIT(31)       /* RD_DATA[31] set while read busy */
#define ADI_RD_VALU_MASK    0xFFFFu
#define ADI_FIFO_FULL       BIT(11)
#define ADI_FIFO_EMPTY      BIT(10)
#define ADI_START2LINE      BIT(31)       /* GSSI_CFG1: 2-line mode */

/* ---- SC2721 PMIC global registers (ADI slave window) ------------------ */
#define ANA_GLB_BASE        (ADI_SLAVE_BASE + 0x0C00u)  /* 0x40388C00 */

#define ANA_LDO_EMMCCORE_REG0   (ANA_GLB_BASE + 0x00E4u)
#define ANA_LDO_EMMCCORE_PD_REG (ANA_GLB_BASE + 0x00E8u)
#define ANA_LDO_EMMCCORE_REG1   (ANA_GLB_BASE + 0x00ECu)
#define BIT_LDO_EMMCCORE_PD     BIT(0)    /* 1 = powered down; clear to enable */

#define ANA_PWR_WR_PROT         (ANA_GLB_BASE + 0x02FCu)
#define PWR_WR_UNLOCK           0x6e7fu    /* value that unlocks power regs */

#define ANA_LDO_USB33_PD_REG    (ANA_GLB_BASE + 0x0124u)  /* vddusb33 (PHY) */
#define BIT_LDO_USB33_PD        BIT(0)    /* 1 = powered down */

/* ---- USB2 UTMI PHY (sharkle: controls live in the AP-AHB OTG_* block) -- *
 * On sharkle the USB2 PHY test/control/reset registers are memory-mapped in
 * the AP-AHB block (NOT an ANLG_PHY block -- ANLG_PHY_G8 is the MIPI-DSI
 * D-PHY). usb_phy_init() mirrors the vendor FDL download-agent bring-up
 * (u-boot drivers/usb/musb-new/sharkle_usb_phy.c): force VBUS-valid, select
 * the 8-bit UTMI datapath, set the sampler, then pulse the OTG/UTMI/PHY soft
 * resets. All offsets/bits are from arch-sharkle ap_ahb.h. */
#define REG_AP_AHB_OTG_PHY_TEST (AP_AHB_BASE + 0x3024u)     /* 0x20E03024 */
#define REG_AP_AHB_OTG_PHY_CTRL (AP_AHB_BASE + 0x3028u)     /* 0x20E03028 */
#define REG_AP_AHB_OTG_CTRL0    (AP_AHB_BASE + 0x302Cu)     /* 0x20E0302C */
#define REG_AP_AHB_OTG_CTRL1    (AP_AHB_BASE + 0x3030u)     /* 0x20E03030 */

/* REG_AP_AHB_OTG_PHY_TEST: force the PHY's VBUS-valid inputs. */
#define BIT_OTG_VBUS_VALID_PHYREG BIT(24)
#define BIT_OTG_VBUS_VALID_EXT    BIT(22)
/* REG_AP_AHB_OTG_PHY_CTRL: UTMI datapath width (clear both = 8-bit). */
#define BIT_UTMI_WIDTH_SEL        BIT(30)
#define BIT_USB2_DATABUS16_8      BIT(29)
/* REG_AP_AHB_OTG_CTRL1: sampler select (vendor sets this bit). */
#define BIT_OTG_SAMPLER_SEL       BIT(20)
/* REG_AP_AHB_AHB_RST (= REG_AP_AHB_RST): OTG core / UTMI / PHY soft resets. */
#define BIT_AP_AHB_OTG_SOFT_RST       BIT(4)
#define BIT_AP_AHB_OTG_UTMI_SOFT_RST  BIT(5)
#define BIT_AP_AHB_OTG_PHY_SOFT_RST   BIT(6)

/* AON power / isolation for the PHY (defensive pre-step; the ROM downloaded
 * us over USB so it is usually already powered -- we only re-affirm it). */
#define REG_AON_APB_PWR_CTRL    (AON_APB_BASE + 0x0024u)    /* 0x402E0024 */
#define BIT_USB_PHY_PD_S        BIT(17)
#define BIT_USB_PHY_PD_L        BIT(16)
#define BIT_USB20_ISO_SW_EN     BIT(7)

#define REG_AP_AHB_OTG_EB       REG_AP_AHB_EB              /* OTG clk in AHB_EB */
#define BIT_AP_AHB_OTG_EB       BIT(4)

#endif /* __SOC_SC9832E_H__ */
