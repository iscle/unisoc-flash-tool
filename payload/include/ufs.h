#ifndef __UFS_H__
#define __UFS_H__

#include "types.h"

/* Geometry of the addressed logical unit, from its Unit Descriptor:
 * block_size  = 1 << bLogicalBlockSize (4096 on LU0 of this device, NOT 512),
 * block_count = qLogicalBlockCount (addressable logical blocks). */
typedef struct {
	uint32_t block_size;
	uint32_t block_count;
} ufs_info_t;

/* Bring up the M-PHY + host controller, start the link at the default (low
 * speed) gear, run device init and identify LU0. No high-speed gear change.
 * Returns SUCCESS/ERROR. */
int ufs_init(void);

/* Snapshot of the identified LU (valid after a successful ufs_init); NULL
 * until the device is ready. */
const ufs_info_t *ufs_get_info(void);

/*
 * One synchronous SCSI READ(10) / WRITE(10) against logical unit `lun`.
 * {lun, lba, count} are absolute, in block_size units. `buf` must own complete
 * 64-byte cache lines in DMA-reachable memory (UFS DMA is not cache-coherent).
 * Returns SUCCESS/ERROR.
 */
int ufs_read(uint32_t lun, uint32_t lba, uint32_t count, uint8_t *buf);
int ufs_write(uint32_t lun, uint32_t lba, uint32_t count, const uint8_t *buf);

#endif /* __UFS_H__ */
