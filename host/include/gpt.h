/*
 * Minimal GPT reader. Partition-name resolution lives host-side (design §5.3):
 * we read raw blocks from the USER partition via the DA and parse the GPT here,
 * keeping the device protocol to raw block I/O only.
 */
#ifndef GPT_H
#define GPT_H

#include "daclient.h"
#include <stdint.h>

#define GPT_MAX_PARTS 160

typedef struct {
	char     name[37];     /* decoded from UTF-16LE */
	uint64_t first_lba;
	uint64_t last_lba;     /* inclusive */
} gpt_part_t;

typedef struct {
	int        count;
	uint32_t   block_size;
	gpt_part_t parts[GPT_MAX_PARTS];
} gpt_t;

/* Read + parse the GPT on the USER partition. Returns DA_OK or a da error. */
int gpt_load(da_ctx *c, gpt_t *g);

/* Resolve a partition name (case-sensitive) to {first_lba, block count}. */
int gpt_find(const gpt_t *g, const char *name, uint64_t *first, uint64_t *count);

void gpt_print(const gpt_t *g);

#endif
