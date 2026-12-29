#include "gpt.h"

#include <stdio.h>
#include <string.h>
#include <stdlib.h>

static uint32_t rd32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }
static uint64_t rd64(const uint8_t *p) { return (uint64_t)rd32(p) | ((uint64_t)rd32(p + 4) << 32); }

int gpt_load(da_ctx *c, gpt_t *g)
{
	uint32_t bs = c->block_size ? c->block_size : 512;
	uint8_t *hdr;
	uint64_t entry_lba;
	uint32_t num, esz, area, blks;
	uint8_t *ent;
	int rc;
	uint32_t i;

	memset(g, 0, sizeof(*g));
	g->block_size = bs;

	/* GPT header lives at LBA 1 of the USER partition (0). da_read transfers a
	 * whole logical block, which is 4096 bytes on a UFS user LU (not 512) --
	 * so the buffer must be block-sized, never a fixed 512-byte array. The GPT
	 * header occupies the first 92 bytes of that block regardless. */
	hdr = malloc(bs);
	if (!hdr)
		return DA_ERR_IO;
	rc = da_read(c, 0 /*USER*/, 1, 1, hdr);
	if (rc != DA_OK) {
		free(hdr);
		return rc;
	}
	if (memcmp(hdr, "EFI PART", 8) != 0) {
		fprintf(stderr, "gpt: no GPT signature at LBA 1\n");
		free(hdr);
		return DA_ERR_PROTO;
	}

	entry_lba = rd64(hdr + 72);
	num = rd32(hdr + 80);
	esz = rd32(hdr + 84);
	free(hdr);
	if (esz < 128 || esz > 512 || num == 0 || num > 4096) {
		fprintf(stderr, "gpt: implausible entries num=%u size=%u\n", num, esz);
		return DA_ERR_PROTO;
	}

	area = num * esz;
	blks = (area + bs - 1) / bs;
	ent = malloc((size_t)blks * bs);
	if (!ent)
		return DA_ERR_IO;

	rc = da_read(c, 0 /*USER*/, (uint32_t)entry_lba, blks, ent);
	if (rc != DA_OK) {
		free(ent);
		return rc;
	}

	for (i = 0; i < num && g->count < GPT_MAX_PARTS; i++) {
		const uint8_t *e = ent + (size_t)i * esz;
		int all_zero = 1, j;
		for (j = 0; j < 16; j++)
			if (e[j]) { all_zero = 0; break; }
		if (all_zero)
			continue;

		gpt_part_t *p = &g->parts[g->count++];
		p->first_lba = rd64(e + 32);
		p->last_lba  = rd64(e + 40);
		/* name: UTF-16LE, 36 code units at offset 56; take low byte */
		for (j = 0; j < 36; j++) {
			uint16_t ch = e[56 + j * 2] | (e[56 + j * 2 + 1] << 8);
			if (ch == 0)
				break;
			p->name[j] = (ch < 0x80) ? (char)ch : '?';
			p->name[j + 1] = 0;
		}
	}

	free(ent);
	return DA_OK;
}

int gpt_find(const gpt_t *g, const char *name, uint64_t *first, uint64_t *count)
{
	int i;
	for (i = 0; i < g->count; i++) {
		if (strcmp(g->parts[i].name, name) == 0) {
			*first = g->parts[i].first_lba;
			*count = g->parts[i].last_lba - g->parts[i].first_lba + 1;
			return 0;
		}
	}
	return -1;
}

void gpt_print(const gpt_t *g)
{
	int i;
	printf("%-20s %12s %12s %14s\n", "NAME", "FIRST_LBA", "BLOCKS", "SIZE");
	for (i = 0; i < g->count; i++) {
		const gpt_part_t *p = &g->parts[i];
		uint64_t blocks = p->last_lba - p->first_lba + 1;
		double mib = (double)blocks * g->block_size / (1024.0 * 1024.0);
		printf("%-20s %12llu %12llu %12.2f M\n", p->name,
		       (unsigned long long)p->first_lba,
		       (unsigned long long)blocks, mib);
	}
}
