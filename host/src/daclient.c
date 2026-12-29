#include "daclient.h"
#include "da_crc.h"

#include <string.h>
#include <stdlib.h>

#define DA_TIMEOUT    5000   /* ms per bulk transfer */
/* Must hold the largest frame the DA will ever send/accept (its reported
 * max_chunk payload + header + da_io_t + CRC). Sized generously so a larger DA
 * chunk needs no host rebuild; the host still clamps requests to the chunk the
 * DA advertises in HELLO. */
#define TXBUF_SIZE    (DA_HDR_SIZE + 16 + 65536 + DA_CRC32_SIZE + 64)

static uint8_t s_tx[TXBUF_SIZE];
static uint8_t s_rx[TXBUF_SIZE];

const char *da_nak_str(uint8_t r)
{
	switch (r) {
	case DA_NAK_NONE:        return "none";
	case DA_NAK_BAD_MAGIC:   return "bad magic";
	case DA_NAK_BAD_HDR_CRC: return "bad header CRC";
	case DA_NAK_BAD_CRC32:   return "bad payload CRC";
	case DA_NAK_BAD_VERSION: return "bad version";
	case DA_NAK_BAD_LENGTH:  return "bad length";
	case DA_NAK_BAD_OPCODE:  return "bad opcode";
	case DA_NAK_BAD_ARG:     return "bad argument";
	case DA_NAK_EMMC_ERR:    return "eMMC error";
	case DA_NAK_NOT_READY:   return "not ready";
	case DA_NAK_TRUNCATED:   return "truncated";
	default:                 return "unknown";
	}
}

/* one raw exchange, no retry */
static int transact_once(da_ctx *c, uint16_t seq, uint8_t op,
			 const void *payload, uint32_t plen,
			 void *resp_payload, uint32_t resp_max,
			 uint32_t *resp_len, uint8_t *nak_reason)
{
	da_hdr_t *th = (da_hdr_t *)s_tx;
	da_hdr_t *rh = (da_hdr_t *)s_rx;
	uint32_t crc32, total, rlen, rcrc;
	int sent, got;

	if (plen > TXBUF_SIZE - DA_HDR_SIZE - DA_CRC32_SIZE)
		return DA_ERR_PROTO;

	th->magic = DA_MAGIC;
	th->version = DA_PROTO_VERSION;
	th->seq = seq;
	th->opcode = op;
	th->flags = 0;
	th->length = plen;
	th->hdr_crc = da_crc16(s_tx, DA_HDR_CRC_COVER);
	if (plen && payload)
		memcpy(s_tx + DA_HDR_SIZE, payload, plen);
	crc32 = da_crc32(s_tx + DA_HDR_SIZE, plen);
	memcpy(s_tx + DA_HDR_SIZE + plen, &crc32, DA_CRC32_SIZE);
	total = DA_HDR_SIZE + plen + DA_CRC32_SIZE;

	sent = usb_bulk_out(c->dev, s_tx, (int)total, DA_TIMEOUT);
	if (sent < 0 || (uint32_t)sent != total)
		return DA_ERR_IO;

	got = usb_bulk_in(c->dev, s_rx, TXBUF_SIZE, DA_TIMEOUT);
	if (got < 0)
		return DA_ERR_IO;
	if ((uint32_t)got < DA_HDR_SIZE + DA_CRC32_SIZE)
		return DA_ERR_PROTO;

	if (rh->magic != DA_MAGIC)
		return DA_ERR_PROTO;
	if (da_crc16(s_rx, DA_HDR_CRC_COVER) != rh->hdr_crc)
		return DA_ERR_PROTO;
	if (rh->seq != seq)
		return DA_ERR_PROTO;

	rlen = rh->length;
	if ((uint32_t)got < DA_HDR_SIZE + rlen + DA_CRC32_SIZE)
		return DA_ERR_PROTO;
	memcpy(&rcrc, s_rx + DA_HDR_SIZE + rlen, DA_CRC32_SIZE);
	if (da_crc32(s_rx + DA_HDR_SIZE, rlen) != rcrc)
		return DA_ERR_PROTO;

	if (rh->flags & DA_FLAG_NAK) {
		if (nak_reason)
			*nak_reason = (rlen >= 1) ? s_rx[DA_HDR_SIZE] : DA_NAK_NONE;
		return DA_ERR_NAK;
	}

	if (resp_payload && resp_max) {
		uint32_t n = rlen < resp_max ? rlen : resp_max;
		memcpy(resp_payload, s_rx + DA_HDR_SIZE, n);
	}
	if (resp_len)
		*resp_len = rlen;
	return DA_OK;
}

int da_transact(da_ctx *c, uint8_t op, const void *payload, uint32_t plen,
		void *resp_payload, uint32_t resp_max, uint32_t *resp_len,
		uint8_t *nak_reason)
{
	int attempt, rc = DA_ERR_IO;

	for (attempt = 0; attempt < 3; attempt++) {
		uint16_t seq = ++c->seq;
		rc = transact_once(c, seq, op, payload, plen, resp_payload,
				   resp_max, resp_len, nak_reason);
		if (rc == DA_OK || rc == DA_ERR_NAK)
			return rc;
		/* transport/protocol fault: resync and retry */
		da_resync(c);
	}
	return rc;
}

int da_hello(da_ctx *c, da_hello_t *out)
{
	uint32_t rlen = 0;
	uint8_t nak = 0;
	int rc = da_transact(c, DA_OP_HELLO, NULL, 0, out, sizeof(*out),
			     &rlen, &nak);
	if (rc != DA_OK)
		return rc;
	if (rlen < sizeof(*out))
		return DA_ERR_PROTO;
	c->max_chunk = out->max_chunk;
	c->block_size = out->block_size;
	c->sec_count = out->sec_count;
	return DA_OK;
}

int da_ping(da_ctx *c)
{
	return da_transact(c, DA_OP_PING, NULL, 0, NULL, 0, NULL, NULL);
}

int da_resync(da_ctx *c)
{
	uint16_t seq = ++c->seq;
	/* best-effort, single shot (don't recurse into da_transact) */
	return transact_once(c, seq, DA_OP_RESYNC, NULL, 0, NULL, 0, NULL, NULL);
}

static uint32_t chunk_blocks(da_ctx *c)
{
	uint32_t bs = c->block_size ? c->block_size : 512;
	uint32_t mc = c->max_chunk ? c->max_chunk : 8192;
	return mc / bs;
}

int da_read(da_ctx *c, uint8_t part, uint32_t lba, uint32_t count, uint8_t *buf)
{
	uint32_t cb = chunk_blocks(c), bs = c->block_size ? c->block_size : 512;
	uint32_t done = 0;

	while (done < count) {
		uint32_t n = count - done;
		uint32_t rlen = 0;
		uint8_t nak = 0;
		da_io_t io;
		int rc;

		if (n > cb)
			n = cb;
		io.partition = part;
		io.rsvd[0] = io.rsvd[1] = io.rsvd[2] = 0;
		io.lba = lba + done;
		io.count = n;

		rc = da_transact(c, DA_OP_READ, &io, sizeof(io),
				 buf + (size_t)done * bs, n * bs, &rlen, &nak);
		if (rc != DA_OK)
			return rc;
		if (rlen != n * bs)
			return DA_ERR_PROTO;
		done += n;
	}
	return DA_OK;
}

int da_write(da_ctx *c, uint8_t part, uint32_t lba, uint32_t count,
	     const uint8_t *buf)
{
	uint32_t cb = chunk_blocks(c), bs = c->block_size ? c->block_size : 512;
	uint32_t done = 0;
	uint8_t *pl = malloc(sizeof(da_io_t) + (size_t)cb * bs);

	if (!pl)
		return DA_ERR_IO;

	while (done < count) {
		uint32_t n = count - done;
		uint8_t nak = 0;
		da_io_t *io = (da_io_t *)pl;
		int rc;

		if (n > cb)
			n = cb;
		io->partition = part;
		io->rsvd[0] = io->rsvd[1] = io->rsvd[2] = 0;
		io->lba = lba + done;
		io->count = n;
		memcpy(pl + sizeof(da_io_t), buf + (size_t)done * bs, n * bs);

		rc = da_transact(c, DA_OP_WRITE, pl, sizeof(da_io_t) + n * bs,
				 NULL, 0, NULL, &nak);
		if (rc != DA_OK) {
			free(pl);
			return rc;
		}
		done += n;
	}
	free(pl);
	return DA_OK;
}

int da_erase(da_ctx *c, uint8_t part, uint32_t lba, uint32_t count)
{
	da_io_t io;
	io.partition = part;
	io.rsvd[0] = io.rsvd[1] = io.rsvd[2] = 0;
	io.lba = lba;
	io.count = count;
	return da_transact(c, DA_OP_ERASE, &io, sizeof(io), NULL, 0, NULL, NULL);
}

int da_dump_log(da_ctx *c, uint8_t *buf, uint32_t max, uint32_t *out_len)
{
	return da_transact(c, DA_OP_DUMP_LOG, NULL, 0, buf, max, out_len, NULL);
}

int da_read_reg(da_ctx *c, uint32_t addr, uint32_t *val)
{
	da_rreg_t r = { addr };
	da_rreg_resp_t resp;
	uint32_t rlen = 0;
	int rc = da_transact(c, DA_OP_READ_REG, &r, sizeof(r), &resp,
			     sizeof(resp), &rlen, NULL);
	if (rc == DA_OK && val)
		*val = resp.value;
	return rc;
}

int da_read_mem(da_ctx *c, uint32_t addr, uint32_t len, uint8_t *buf)
{
	uint32_t cb = c->max_chunk ? c->max_chunk : 0x2000;
	uint32_t done = 0;

	cb &= ~3u;                      /* keep each chunk word-aligned */
	if (cb == 0)
		cb = 4;

	while (done < len) {
		uint32_t n = len - done;
		uint32_t rlen = 0;
		uint8_t nak = 0;
		da_rmem_t rm;
		int rc;

		if (n > cb)
			n = cb;
		rm.addr = addr + done;
		rm.len  = n;
		rc = da_transact(c, DA_OP_READ_MEM, &rm, sizeof(rm),
				 buf + done, n, &rlen, &nak);
		if (rc != DA_OK)
			return rc;
		if (rlen != n)
			return DA_ERR_PROTO;
		done += n;
	}
	return DA_OK;
}

int da_write_reg(da_ctx *c, uint32_t addr, uint32_t val)
{
	da_wreg_t w = { addr, val };
	return da_transact(c, DA_OP_WRITE_REG, &w, sizeof(w), NULL, 0, NULL, NULL);
}

int da_reset(da_ctx *c, uint32_t mode)
{
	da_reset_t r = { mode };
	return da_transact(c, DA_OP_RESET, &r, sizeof(r), NULL, 0, NULL, NULL);
}

int da_init(da_ctx *c, uint32_t which)
{
	da_init_t r = { which };
	return da_transact(c, DA_OP_INIT, &r, sizeof(r), NULL, 0, NULL, NULL);
}
