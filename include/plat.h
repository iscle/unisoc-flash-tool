/*
 * Platform (SoC + PMIC) register addresses used by the payload bring-up.
 *
 * These are register *facts* for the SC9832E (SharkLE) + SC2721 PMIC, taken
 * from the BSP's own headers (arch-sharkle chip_sharkle and power sc2721 headers).
 * The names and groupings here are our own; no BSP code is reused.
 */
#ifndef __PLAT_H__
#define __PLAT_H__

#include "common.h"

/* ---- Controller bases ------------------------------------------------- */
#define AON_APB_BASE        0x402E0000u
#define AP_AHB_BASE         0x20E00000u
#define AP_APB_BASE         0x71300000u
#define AP_CLK_CORE_BASE    0x21500000u

/* AON_APB enable/reset for the ADI (SPI-to-PMIC) controller */
#define REG_AON_APB_EB0     (AON_APB_BASE + 0x0000u)
#define REG_AON_APB_RST0    (AON_APB_BASE + 0x0008u)
#define BIT_ADI_EB          BIT(16)
#define BIT_ADI_SOFT_RST    BIT(17)

/* AP-AHB gate + soft reset for the eMMC controller */
#define REG_AP_AHB_EB       (AP_AHB_BASE + 0x0000u)
#define REG_AP_AHB_RST      (AP_AHB_BASE + 0x0004u)
#define BIT_AP_AHB_EMMC_EB        BIT(11)
#define BIT_AP_AHB_EMMC_SOFT_RST  BIT(14)

/* AP clock-core: eMMC 2x clock source select. Writing 0x3 selects the
 * twpll_384m source (the 384 MHz eMMC base clock). */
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

/* ---- API -------------------------------------------------------------- */
/* ADI primitives (16-bit PMIC registers over the ADI SPI bus). */
void     adi_init(void);
int      adi_read(uintptr_t ana_reg);                 /* <0 on error */
void     adi_write(uintptr_t ana_reg, uint16_t val);
void     adi_setclr(uintptr_t ana_reg, uint16_t set, uint16_t clr);

/* One-shot bring-up performed by the payload (no DRAM). Enables the ADI bus,
 * the eMMC core LDO, the eMMC AHB gate + clock source, and resets the eMMC
 * controller gate. Idempotent / defensive: safe even though the BootROM has
 * already brought up the PLLs and (usually) the PMIC before we run. */
void     plat_bringup(void);

#endif /* __PLAT_H__ */
