/*
 * Android sparse-image support for the host tool.
 *
 * flash_image() streams an image to the device a bounded buffer at a time
 * (never loading the whole file into RAM). It auto-detects the Android sparse
 * format (magic 0xed26ff3a): a sparse image is expanded on the fly — RAW/FILL
 * chunks are written to their absolute block offset, DONT_CARE ranges are
 * skipped, CRC32 records are ignored — so only real data crosses the wire.
 * A non-sparse file is streamed verbatim.
 */
#ifndef SPARSE_H
#define SPARSE_H

#include "daclient.h"
#include <stdint.h>
#include <stdio.h>

/*
 * Write the image in `f` to `part`, starting at `base_lba` (512-byte blocks).
 * `max_blocks` is the destination size in 512-byte blocks for a bounds check
 * (0 disables the check). `label` is used only for progress/error messages.
 * Returns DA_OK or a negative DA_ERR_*.
 */
int flash_image(da_ctx *c, FILE *f, uint8_t part, uint64_t base_lba,
		uint64_t max_blocks, const char *label);

#endif /* SPARSE_H */
