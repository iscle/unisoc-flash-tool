/*
 * Spreadtrum eMMC controller: SDHCI "v40" register map (Host Version 4 mode).
 * Driven with SDMA (64-bit addressing): this controller is DMA-only, so every
 * data command programs the SDMA system address and the CPU never touches the
 * Buffer Data Port. On sc9832e the SDMA master only reaches low iRAM, so the
 * driver's buffers are pinned there (see emmc.c / proto.c). Register facts from
 * the BSP sdio_reg_r8p0.h; layout and command encoding re-expressed here, no
 * BSP code reused.
 */
#ifndef __EMMC_REGS_H__
#define __EMMC_REGS_H__

#include "types.h"
#include "config.h"

typedef struct {
	volatile uint32_t DMA_BLK_COUNT;    /* 0x00 32-bit block count (v4)     */
	volatile uint32_t DMA_BLK_SIZE;     /* 0x04 blksz[11:0] sdma-bound[14:12] */
	volatile uint32_t CMD_ARGUMENT;     /* 0x08 argument                    */
	volatile uint32_t CMD_TRANSMODE;    /* 0x0C transmode[15:0] cmd[31:16]  */
	volatile uint32_t RSP0;             /* 0x10 response [31:0]             */
	volatile uint32_t RSP1;             /* 0x14 response [63:32]            */
	volatile uint32_t RSP2;             /* 0x18 response [95:64]            */
	volatile uint32_t RSP3;             /* 0x1C response [127:96]           */
	volatile uint32_t BUFFER_PORT;      /* 0x20 PIO data port               */
	volatile uint32_t PRESENT_STAT;     /* 0x24 present state               */
	volatile uint32_t HOST_CTL1;        /* 0x28 host ctl1 / pwr / dma-sel   */
	volatile uint32_t EMMC_CLK_CTRL;    /* 0x2C clk + timeout + soft reset  */
	volatile uint32_t INT_STA;          /* 0x30 normal[15:0] error[31:16]   */
	volatile uint32_t INT_STA_EN;       /* 0x34 status enable               */
	volatile uint32_t INT_SIG_EN;       /* 0x38 signal (IRQ) enable         */
	volatile uint32_t HOST_CTL2;        /* 0x3C auto-cmd err / host ctl2    */
	volatile uint32_t CAPABILITY;       /* 0x40                             */
	volatile uint32_t CAPABILITY_H;     /* 0x44                             */
	volatile uint32_t RES48;            /* 0x48                             */
	volatile uint32_t RES4C;            /* 0x4C                             */
	volatile uint32_t FORCE_EVT;        /* 0x50                             */
	volatile uint32_t ADMA_ERR;         /* 0x54                             */
	volatile uint32_t SYS_ADDR_L;       /* 0x58 (ADMA/SDMA) system addr lo  */
	volatile uint32_t SYS_ADDR_H;       /* 0x5C system addr hi              */
} emmc_reg_t;

#define EMMC ((emmc_reg_t *)(uintptr_t)EMMC_BASE_ADDR)

/* CMD_TRANSMODE: command-word fields ([31:16] half) */
#define CMD_RSP_136        (0x1u << 16)
#define CMD_RSP_48         (0x2u << 16)
#define CMD_RSP_48_BUSY    (0x3u << 16)
#define CMD_CRC_CHK        BIT(19)
#define CMD_INDEX_CHK      BIT(20)
#define CMD_DATA_PRESENT   BIT(21)
#define CMD_INDEX(i)       ((uint32_t)(i) << 24)

#define RSP_NONE           0u
#define RSP_R1             (CMD_RSP_48 | CMD_INDEX_CHK | CMD_CRC_CHK)
#define RSP_R1B            (CMD_RSP_48_BUSY | CMD_INDEX_CHK | CMD_CRC_CHK)
#define RSP_R2             (CMD_RSP_136 | CMD_CRC_CHK)
#define RSP_R3             (CMD_RSP_48)

/* CMD_TRANSMODE: transfer-mode fields ([15:0] half) */
#define TM_DMA_EN          BIT(0)
#define TM_BLK_CNT_EN      BIT(1)
#define TM_AUTO_CMD12      BIT(2)
#define TM_DIR_READ        BIT(4)   /* 1 = card->host (read) */
#define TM_MULTIBLK        BIT(5)

/* HOST_CTL1 */
#define HC1_DMA_SEL_MASK   0x18u    /* bits[4:3]; 00 = SDMA */
#define HC1_BUSWIDTH_4BIT  BIT(1)
#define HC1_BUSWIDTH_8BIT  BIT(5)

/* HOST_CTL2 */
#define HC2_ENABLE_64BIT   0x20000000u  /* 64-bit system addressing (bit 29) */

/* DMA_BLK_SIZE[14:12]: the SDMA engine pauses with INT_DMA at every multiple of
 * (4 KiB << field). The driver keeps each transfer within one boundary (the
 * staging buffer is small), so the 16 KiB setting (field 2) is used and no
 * boundary servicing is ever needed. */
#define BLKSZ_SDMA_BOUND_16K  (2u << 12)

/* EMMC_CLK_CTRL */
#define CLK_INT_EN         BIT(0)
#define CLK_INT_STABLE     BIT(1)
#define CLK_SD_EN          BIT(2)
#define CLK_DIV_SHIFT      6        /* 10-bit divider at [15:6] */
#define CLK_TIMEOUT_SHIFT  16       /* [19:16] data timeout counter */
#define CLK_RST_ALL        BIT(24)
#define CLK_RST_DAT        BIT(25)
#define CLK_RST_CMD        BIT(26)
/* SPRD vendor bit in the SDHCI Software Reset byte (0x2F -> bit 27 of 0x2C):
 * the eMMC hardware reset (RST_n) control. 1 = normal, 0 = card held in reset.
 * SDHCI_RESET_ALL wipes the whole register and so clears this bit, which holds
 * the card in reset and makes it ignore every command (CMD1 Command Timeout).
 * It MUST be re-asserted after a full reset -- mainline sdhci-sprd preserves it
 * on every write to this register. */
#define CLK_HW_RESET_CARD  BIT(27)

/* INT_STA normal [15:0] */
#define INT_CMD_COMPLETE   BIT(0)
#define INT_XFER_COMPLETE  BIT(1)
#define INT_DMA            BIT(3)
#define INT_BUF_WR_RDY     BIT(4)
#define INT_BUF_RD_RDY     BIT(5)
#define INT_ERR            BIT(15)
/* INT_STA error [31:16] */
#define INT_ERR_CMD_TIMEOUT  BIT(16)
#define INT_ERR_CMD_CRC      BIT(17)
#define INT_ERR_CMD_END      BIT(18)
#define INT_ERR_CMD_INDEX    BIT(19)
#define INT_ERR_DATA_TIMEOUT BIT(20)
#define INT_ERR_DATA_CRC     BIT(21)
#define INT_ERR_DATA_END     BIT(22)
#define INT_ERR_ADMA         BIT(25)
#define INT_ERR_MASK         0xFFFF0000u

/* The status bits the BSP latches (SDHCI_INT_CMD_MASK | SDHCI_INT_DATA_MASK).
 * The remaining bits, vendor-specific errors included, are never enabled. */
#define INT_ENABLE_MASK \
	(INT_CMD_COMPLETE | INT_XFER_COMPLETE | INT_DMA | \
	 INT_BUF_WR_RDY | INT_BUF_RD_RDY | \
	 INT_ERR_CMD_TIMEOUT | INT_ERR_CMD_CRC | INT_ERR_CMD_END | \
	 INT_ERR_CMD_INDEX | INT_ERR_DATA_TIMEOUT | INT_ERR_DATA_CRC | \
	 INT_ERR_DATA_END | INT_ERR_ADMA)

/* eMMC commands */
#define MMC_GO_IDLE_STATE          0
#define MMC_SEND_OP_COND           1
#define MMC_ALL_SEND_CID           2
#define MMC_SET_RELATIVE_ADDR      3
#define MMC_SWITCH_CMD             6
#define MMC_SELECT_CARD            7
#define MMC_SEND_EXT_CSD           8
#define MMC_STOP_TRANSMISSION      12
#define MMC_SEND_STATUS            13
#define MMC_SET_BLOCKLEN           16
#define MMC_READ_SINGLE_BLOCK      17
#define MMC_READ_MULTIPLE_BLOCK    18
#define MMC_WRITE_BLOCK            24
#define MMC_WRITE_MULTIPLE_BLOCK   25
#define MMC_ERASE_GROUP_START      35
#define MMC_ERASE_GROUP_END        36
#define MMC_ERASE                  38

#define MMC_OCR_SECTOR_MODE        0x40000000u
#define MMC_OCR_POWERUP            0x80000000u   /* OCR bit31 = not busy */
#define MMC_OCR_ARG                (0x00FF8000u | MMC_OCR_SECTOR_MODE)

/* CMD6 SWITCH argument encoding */
#define SWITCH_WRITE_BYTE          (3u << 24)
#define SWITCH_CMD_SET             (1u << 0)
#define SWITCH_ARG(index, value) \
	(SWITCH_WRITE_BYTE | SWITCH_CMD_SET | ((uint32_t)(index) << 16) | \
	 ((uint32_t)(value) << 8))

/* EXT_CSD byte indices */
#define EXT_CSD_PARTITION_CONFIG   179
#define EXT_CSD_BUS_WIDTH          183
#define EXT_CSD_HS_TIMING          185
#define EXT_CSD_SEC_COUNT          212   /* 4 bytes LE */

/* EXT_CSD values */
#define EXT_CSD_BUS_WIDTH_8        2
#define EXT_CSD_HS_TIMING_HS       1

/* PARTITION_CONFIG: boot-enable field forces BOOT1 (001<<3 = 0x08) as the BSP
 * does, OR'd with the access code in [2:0]. */
#define PART_CFG_BOOT_EN           0x08u
#define PART_ACCESS_USER           0
#define PART_ACCESS_BOOT1          1
#define PART_ACCESS_BOOT2          2
#define PART_ACCESS_RPMB           3

#endif /* __EMMC_REGS_H__ */
