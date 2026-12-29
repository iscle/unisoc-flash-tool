/*
 * Custom download-agent protocol client (stage 1): talks to the running DA
 * using the framed, CRC-checked protocol in da_proto.h. Handles chunking,
 * CRC validation, sequence tracking and NAK-driven retry.
 */
#ifndef DACLIENT_H
#define DACLIENT_H

#include "usb_transport.h"
#include "da_proto.h"
#include <stdint.h>
#include <stdio.h>

typedef struct {
	usb_dev_t *dev;
	uint16_t   seq;
	uint32_t   max_chunk;   /* from HELLO; data bytes per frame   */
	uint32_t   block_size;  /* from HELLO; 512                    */
	uint32_t   sec_count;   /* USER capacity in blocks            */
} da_ctx;

enum { DA_OK = 0, DA_ERR_IO = -1, DA_ERR_PROTO = -2, DA_ERR_NAK = -3 };

/* One request/response exchange (single frame each way), with transport retry
 * and one automatic RESYNC+retry on a protocol/NAK fault. On a NAK the reason
 * byte is stored in *nak_reason (if non-NULL). resp_payload/resp_len receive
 * the response payload (resp_len may be NULL). */
int da_transact(da_ctx *c, uint8_t op, const void *payload, uint32_t plen,
		void *resp_payload, uint32_t resp_max, uint32_t *resp_len,
		uint8_t *nak_reason);

int da_hello(da_ctx *c, da_hello_t *out);
int da_ping(da_ctx *c);
int da_resync(da_ctx *c);

/* Block I/O over an arbitrary span, auto-chunked to max_chunk. */
int da_read(da_ctx *c, uint8_t part, uint32_t lba, uint32_t count, uint8_t *buf);
int da_write(da_ctx *c, uint8_t part, uint32_t lba, uint32_t count,
	     const uint8_t *buf);
int da_erase(da_ctx *c, uint8_t part, uint32_t lba, uint32_t count);

int da_dump_log(da_ctx *c, uint8_t *buf, uint32_t max, uint32_t *out_len);
int da_read_reg(da_ctx *c, uint32_t addr, uint32_t *val);
/* Bulk read `len` bytes of absolute memory/ROM (auto-chunked to max_chunk). */
int da_read_mem(da_ctx *c, uint32_t addr, uint32_t len, uint8_t *buf);
int da_write_reg(da_ctx *c, uint32_t addr, uint32_t val);
int da_reset(da_ctx *c, uint32_t mode);
int da_init(da_ctx *c, uint32_t which);

const char *da_nak_str(uint8_t reason);

#endif
