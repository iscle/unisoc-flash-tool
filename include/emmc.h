#ifndef __EMMC_H__
#define __EMMC_H__

#include "types.h"

/* Logical partition selectors on the wire / API. */
#define EMMC_PART_USER   0
#define EMMC_PART_BOOT1  1
#define EMMC_PART_BOOT2  2
#define EMMC_PART_RPMB   3

#define EMMC_BLOCK_SIZE  512

typedef struct {
	uint32_t cid[4];        /* raw CMD2 response words (RSP0..3)        */
	uint32_t sec_count;     /* EXT_CSD[212..215]: total 512-byte sectors */
	uint16_t block_size;    /* always 512                                */
	uint16_t rca;           /* relative card address                     */
	uint8_t  bus_width;     /* 1 or 8                                     */
	uint8_t  hs;            /* high-speed timing enabled                 */
} emmc_info_t;

/* Initialize controller + card. Returns SUCCESS/ERROR. */
int emmc_init(void);

/* Snapshot of discovered card parameters (valid after emmc_init). */
const emmc_info_t *emmc_get_info(void);

/*
 * Block I/O. All are absolutely addressed: {partition, lba, count}. The driver
 * selects the partition, performs the transfer, and restores the USER
 * partition before returning. buf must be aligned to 8 bytes for DMA.
 */
int emmc_read(uint32_t partition, uint32_t lba, uint32_t count, uint8_t *buf);
int emmc_write(uint32_t partition, uint32_t lba, uint32_t count, const uint8_t *buf);
int emmc_erase(uint32_t partition, uint32_t lba, uint32_t count);

#endif /* __EMMC_H__ */
