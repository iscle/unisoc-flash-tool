/*
 * Android sparse-image streaming writer. See sparse.h.
 *
 * The on-disk sparse format is little-endian; the host is assumed little-endian
 * (x86/ARM), so the packed headers are read straight off the file.
 */
#include "sparse.h"
#include "daclient.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <inttypes.h>

#define SPARSE_MAGIC      0xed26ff3au
#define CHUNK_TYPE_RAW    0xCAC1u
#define CHUNK_TYPE_FILL   0xCAC2u
#define CHUNK_TYPE_DONTC  0xCAC3u
#define CHUNK_TYPE_CRC32  0xCAC4u

typedef struct __attribute__((packed)) {
	uint32_t magic;
	uint16_t major;
	uint16_t minor;
	uint16_t file_hdr_sz;
	uint16_t chunk_hdr_sz;
	uint32_t blk_sz;
	uint32_t total_blks;
	uint32_t total_chunks;
	uint32_t image_crc;
} sparse_header_t;

typedef struct __attribute__((packed)) {
	uint16_t type;
	uint16_t rsvd;
	uint32_t chunk_sz;   /* size in output blocks of blk_sz */
	uint32_t total_sz;   /* bytes on disk incl. this 12-byte header */
} chunk_header_t;

/* Streaming buffer: 1 MiB, a multiple of both 512 and 4 (fill pattern). */
#define BUF_SZ (1u << 20)

/* Push a block-aligned buffer of `len` bytes to the device at *lba. */
static int push(da_ctx *c, uint8_t part, uint64_t *lba, const uint8_t *buf,
		uint32_t len, uint32_t bs)
{
	uint32_t nblk = len / bs;
	int rc = da_write(c, part, (uint32_t)*lba, nblk, buf);
	if (rc != DA_OK)
		return rc;
	*lba += nblk;
	return DA_OK;
}

/* Copy `nbytes` from file `f` to the device at *lba, in BUF_SZ pieces.
 * `nbytes` must be a multiple of `bs`. */
static int stream_file(da_ctx *c, uint8_t part, uint64_t *lba, FILE *f,
		       uint64_t nbytes, uint8_t *buf, uint32_t bs)
{
	while (nbytes) {
		uint32_t take = nbytes > BUF_SZ ? BUF_SZ : (uint32_t)nbytes;
		if (fread(buf, 1, take, f) != take) {
			fprintf(stderr, "sparse: short read (%u bytes)\n", take);
			return DA_ERR_IO;
		}
		int rc = push(c, part, lba, buf, take, bs);
		if (rc != DA_OK)
			return rc;
		nbytes -= take;
	}
	return DA_OK;
}

/* Write `nbytes` of the repeating 4-byte `fill` pattern to the device. */
static int stream_fill(da_ctx *c, uint8_t part, uint64_t *lba, uint32_t fill,
		       uint64_t nbytes, uint8_t *buf, uint32_t bs)
{
	uint32_t i;
	for (i = 0; i < BUF_SZ; i += 4)
		memcpy(buf + i, &fill, 4);
	while (nbytes) {
		uint32_t take = nbytes > BUF_SZ ? BUF_SZ : (uint32_t)nbytes;
		int rc = push(c, part, lba, buf, take, bs);
		if (rc != DA_OK)
			return rc;
		nbytes -= take;
	}
	return DA_OK;
}

static void progress(const char *label, uint64_t done, uint64_t total)
{
	if (total)
		fprintf(stderr, "\r%s: %5.1f%% (%" PRIu64 "/%" PRIu64 " MiB)   ",
			label, 100.0 * (double)done / (double)total,
			done >> 20, total >> 20);
	else
		fprintf(stderr, "\r%s: %" PRIu64 " MiB   ", label, done >> 20);
	fflush(stderr);
}

static int flash_sparse(da_ctx *c, FILE *f, uint8_t part, uint64_t base_lba,
			uint64_t max_blocks, const char *label,
			const sparse_header_t *h, uint8_t *buf, uint32_t bs)
{
	uint32_t spb = h->blk_sz / bs;           /* device blocks per sparse block */
	uint64_t out_blocks = (uint64_t)h->total_blks * spb;
	uint64_t total_bytes = (uint64_t)h->total_blks * h->blk_sz;
	uint64_t lba = base_lba;
	uint64_t written_bytes = 0;
	uint32_t ci;

	if (h->blk_sz == 0 || (h->blk_sz % bs) != 0) {
		fprintf(stderr, "sparse: block size %u not a multiple of %u\n",
			h->blk_sz, bs);
		return DA_ERR_IO;
	}
	if (max_blocks && out_blocks > max_blocks) {
		fprintf(stderr,
			"sparse: image needs %" PRIu64 " blocks, '%s' holds %" PRIu64 "\n",
			out_blocks, label, max_blocks);
		return DA_ERR_IO;
	}

	/* Skip any extra bytes in an oversized file header. */
	if (h->file_hdr_sz > sizeof(*h) &&
	    fseek(f, h->file_hdr_sz - (long)sizeof(*h), SEEK_CUR) != 0)
		return DA_ERR_IO;

	fprintf(stderr, "flash: %s sparse %ux%u blocks (%" PRIu64 " MiB) -> %s lba %" PRIu64 "\n",
		label, h->total_blks, h->blk_sz, total_bytes >> 20, label, base_lba);

	for (ci = 0; ci < h->total_chunks; ci++) {
		chunk_header_t ch;
		if (fread(&ch, 1, sizeof(ch), f) != sizeof(ch)) {
			fprintf(stderr, "\nsparse: truncated at chunk %u\n", ci);
			return DA_ERR_IO;
		}
		/* Honour a header size larger than 12 bytes. */
		if (h->chunk_hdr_sz > sizeof(ch) &&
		    fseek(f, h->chunk_hdr_sz - (long)sizeof(ch), SEEK_CUR) != 0)
			return DA_ERR_IO;

		uint64_t out_bytes = (uint64_t)ch.chunk_sz * h->blk_sz;
		uint64_t data_bytes;
		int rc = DA_OK;

		/* total_sz counts this chunk's header + its on-disk data; a value
		 * below the header size is a malformed image (would underflow). */
		if (ch.total_sz < h->chunk_hdr_sz) {
			fprintf(stderr, "\nsparse: bad chunk %u total_sz %u < hdr %u\n",
				ci, ch.total_sz, h->chunk_hdr_sz);
			return DA_ERR_IO;
		}
		data_bytes = ch.total_sz - h->chunk_hdr_sz;

		switch (ch.type) {
		case CHUNK_TYPE_RAW:
			if (data_bytes != out_bytes) {
				fprintf(stderr, "\nsparse: bad RAW chunk %u (%" PRIu64
					" data vs %" PRIu64 " out)\n", ci, data_bytes, out_bytes);
				return DA_ERR_IO;
			}
			rc = stream_file(c, part, &lba, f, out_bytes, buf, bs);
			written_bytes += out_bytes;
			break;
		case CHUNK_TYPE_FILL: {
			uint32_t fill = 0;
			if (data_bytes != 4 || fread(&fill, 1, 4, f) != 4) {
				fprintf(stderr, "\nsparse: bad FILL chunk %u\n", ci);
				return DA_ERR_IO;
			}
			rc = stream_fill(c, part, &lba, fill, out_bytes, buf, bs);
			written_bytes += out_bytes;
			break;
		}
		case CHUNK_TYPE_DONTC:
			lba += (uint64_t)ch.chunk_sz * spb;   /* skip, write nothing */
			written_bytes += out_bytes;
			break;
		case CHUNK_TYPE_CRC32:
			if (data_bytes && fseek(f, (long)data_bytes, SEEK_CUR) != 0)
				return DA_ERR_IO;
			break;
		default:
			fprintf(stderr, "\nsparse: unknown chunk type 0x%04x at %u\n",
				ch.type, ci);
			return DA_ERR_IO;
		}
		if (rc != DA_OK) {
			fprintf(stderr, "\nsparse: write failed at chunk %u (lba %" PRIu64 ")\n",
				ci, lba);
			return rc;
		}
		progress(label, written_bytes, total_bytes);
	}
	fprintf(stderr, "\n");

	if (lba - base_lba != out_blocks)
		fprintf(stderr, "sparse: warning: wrote %" PRIu64 " blocks, header implies %" PRIu64 "\n",
			lba - base_lba, out_blocks);
	return DA_OK;
}

static int flash_raw(da_ctx *c, FILE *f, uint8_t part, uint64_t base_lba,
		     uint64_t max_blocks, const char *label, uint8_t *buf,
		     uint32_t bs)
{
	uint64_t lba = base_lba, done = 0, total;
	long cur = ftell(f);

	fseek(f, 0, SEEK_END);
	total = (uint64_t)ftell(f) - (cur < 0 ? 0 : (uint64_t)cur);
	fseek(f, cur < 0 ? 0 : cur, SEEK_SET);

	if (max_blocks && (total + bs - 1) / bs > max_blocks) {
		fprintf(stderr, "flash: image (%" PRIu64 " blocks) exceeds '%s' (%" PRIu64 ")\n",
			(total + bs - 1) / bs, label, max_blocks);
		return DA_ERR_IO;
	}
	fprintf(stderr, "flash: %s raw %" PRIu64 " MiB -> %s lba %" PRIu64 "\n",
		label, total >> 20, label, base_lba);

	while (done < total) {
		uint64_t left = total - done;
		uint32_t take = left > BUF_SZ ? BUF_SZ : (uint32_t)left;
		uint32_t padded = (take + bs - 1) / bs * bs;
		if (padded != take)
			memset(buf + take, 0, padded - take);   /* zero-pad final block */
		if (fread(buf, 1, take, f) != take)
			return DA_ERR_IO;
		int rc = push(c, part, &lba, buf, padded, bs);
		if (rc != DA_OK)
			return rc;
		done += take;
		progress(label, done, total);
	}
	fprintf(stderr, "\n");
	return DA_OK;
}

int flash_image(da_ctx *c, FILE *f, uint8_t part, uint64_t base_lba,
		uint64_t max_blocks, const char *label)
{
	uint32_t bs = c->block_size ? c->block_size : 512;
	sparse_header_t h;
	uint8_t *buf;
	int rc;

	if (fread(&h, 1, sizeof(h), f) != sizeof(h)) {
		fprintf(stderr, "flash: cannot read image header\n");
		return DA_ERR_IO;
	}

	buf = malloc(BUF_SZ);
	if (!buf)
		return DA_ERR_IO;

	if (h.magic == SPARSE_MAGIC && h.major == 1) {
		rc = flash_sparse(c, f, part, base_lba, max_blocks, label, &h, buf, bs);
	} else {
		fseek(f, 0, SEEK_SET);   /* not sparse: stream verbatim */
		rc = flash_raw(c, f, part, base_lba, max_blocks, label, buf, bs);
	}

	free(buf);
	return rc;
}
