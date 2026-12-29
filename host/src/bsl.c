#include "bsl.h"
#include "da_crc.h"      /* da_crc16 == spd_crc16 (poly 0x1021, init 0) */

#include <stdio.h>
#include <string.h>

#define HDLC_FLAG    0x7e
#define HDLC_ESCAPE  0x7d
#define BSL_TIMEOUT  3000   /* ms (default) */

/* ---- transfer timeout (tunable for connect-retry polling) ---- */

static unsigned g_timeout = BSL_TIMEOUT;

void bsl_set_timeout(unsigned ms)
{
	g_timeout = ms ? ms : BSL_TIMEOUT;
}

/* ---- checksum selection ---- */

static bsl_crc_mode_t g_crc_mode = BSL_CRC16;

void bsl_set_crc(bsl_crc_mode_t mode)
{
	g_crc_mode = mode;
}

/* Spreadtrum 16-bit one's-complement frame checksum (dl_crc.c frm_chk).
 * The stock FDL1 validates USB packets with THIS, not CRC-16. It sums the
 * buffer as little-endian 16-bit words (device is ARM LE), folds the carries,
 * and returns the one's complement. Appending the result little-endian makes
 * the device's own frm_chk over header+content+checksum come out to 0. */
static uint16_t frm_chk(const uint8_t *src, int len)
{
	uint32_t sum = 0;
	while (len > 3) {
		sum += (uint16_t)(src[0] | (src[1] << 8)); src += 2;
		sum += (uint16_t)(src[0] | (src[1] << 8)); src += 2;
		len -= 4;
	}
	switch (len & 0x03) {
	case 2:
		sum += (uint16_t)(src[0] | (src[1] << 8));
		break;
	case 3:
		sum += (uint16_t)(src[0] | (src[1] << 8)); src += 2;
		sum += src[0];
		break;
	case 1:
		sum += src[0];
		break;
	default:
		break;
	}
	sum = (sum >> 16) + (sum & 0xffff);
	sum += (sum >> 16);
	return (uint16_t)(~sum);
}

/* ---- framing ---- */

static int transcode(uint8_t *dst, const uint8_t *src, int n)
{
	int o = 0, i;
	for (i = 0; i < n; i++) {
		uint8_t b = src[i];
		if (b == HDLC_FLAG || b == HDLC_ESCAPE) {
			dst[o++] = HDLC_ESCAPE;
			dst[o++] = b ^ 0x20;
		} else {
			dst[o++] = b;
		}
	}
	return o;
}

/* Build pkt = [type BE16][len BE16][data][crc16 BE16], then frame it. */
static int bsl_frame(uint8_t *out, int type, const uint8_t *data, int len)
{
	uint8_t pkt[8 + 65536];
	int n = 0, o;
	uint16_t crc;

	pkt[n++] = (type >> 8) & 0xff;
	pkt[n++] = type & 0xff;
	pkt[n++] = (len >> 8) & 0xff;
	pkt[n++] = len & 0xff;
	if (len) {
		memcpy(pkt + n, data, len);
		n += len;
	}
	if (g_crc_mode == BSL_FRMCHK) {
		/* FDL1 stage: 16-bit frame sum, appended little-endian. */
		uint16_t s = frm_chk(pkt, n);
		pkt[n++] = s & 0xff;
		pkt[n++] = (s >> 8) & 0xff;
	} else {
		/* BootROM stage: CRC-16/XMODEM, appended big-endian. */
		crc = da_crc16(pkt, n);
		pkt[n++] = (crc >> 8) & 0xff;
		pkt[n++] = crc & 0xff;
	}

	o = 0;
	out[o++] = HDLC_FLAG;
	o += transcode(out + o, pkt, n);
	out[o++] = HDLC_FLAG;
	return o;
}

static int bsl_send(usb_dev_t *d, int type, const uint8_t *data, int len)
{
	static uint8_t out[2 * (8 + 65536)];
	int n = bsl_frame(out, type, data, len);
	int rc = usb_bulk_out(d, out, n, g_timeout);
	return (rc == n) ? 0 : -1;
}

/* Receive one framed reply; return the BSL response type, or <0. */
static int bsl_recv_type(usb_dev_t *d)
{
	uint8_t raw[4096], pkt[4096];
	int n, i, o = 0, in = 0;

	n = usb_bulk_in(d, raw, sizeof(raw), g_timeout);
	if (n <= 0)
		return -1;

	/* De-frame: strip leading/trailing 0x7e, un-escape 0x7d. */
	for (i = 0; i < n; i++) {
		uint8_t b = raw[i];
		if (b == HDLC_FLAG) {
			if (!in) { in = 1; continue; }   /* frame start */
			break;                           /* frame end   */
		}
		if (!in)
			continue;
		if (b == HDLC_ESCAPE) {
			if (++i >= n)
				break;
			pkt[o++] = raw[i] ^ 0x20;
		} else {
			pkt[o++] = b;
		}
		if (o >= (int)sizeof(pkt))
			break;
	}
	if (o < 4)
		return -1;
	return (pkt[0] << 8) | pkt[1];   /* type is BE u16 */
}

static int bsl_cmd(usb_dev_t *d, int type, const uint8_t *data, int len)
{
	int rep;
	if (bsl_send(d, type, data, len) != 0)
		return -1;
	rep = bsl_recv_type(d);
	if (rep != BSL_REP_ACK) {
		fprintf(stderr, "bsl: cmd 0x%02x -> reply 0x%02x (expected ACK)\n",
			type, rep);
		return -1;
	}
	return 0;
}

static void be32(uint8_t *p, uint32_t v)
{
	p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v;
}

/* Receive one framed reply, returning its type and copying up to `maxlen`
 * payload bytes (the data between the 4-byte header and the trailing CRC16). */
static int bsl_recv(usb_dev_t *d, uint8_t *payload, int maxlen, int *outlen)
{
	uint8_t raw[4096], pkt[4096];
	int n, i, o = 0, in = 0, len;

	n = usb_bulk_in(d, raw, sizeof(raw), g_timeout);
	if (n <= 0)
		return -1;
	for (i = 0; i < n; i++) {
		uint8_t b = raw[i];
		if (b == HDLC_FLAG) {
			if (!in) { in = 1; continue; }
			break;
		}
		if (!in)
			continue;
		if (b == HDLC_ESCAPE) {
			if (++i >= n) break;
			pkt[o++] = raw[i] ^ 0x20;
		} else {
			pkt[o++] = b;
		}
		if (o >= (int)sizeof(pkt)) break;
	}
	if (o < 4)
		return -1;
	len = (pkt[2] << 8) | pkt[3];        /* declared payload length */
	if (len > o - 4) len = o - 4;         /* clamp to what we actually got */
	if (outlen) *outlen = len;
	if (payload && len > 0) {
		if (len > maxlen) len = maxlen;
		memcpy(payload, pkt + 4, len);
	}
	return (pkt[0] << 8) | pkt[1];
}

/* Stage-0 handshake: autobaud 0x7e -> VER, then CONNECT. */
static int bsl_hello_connect(usb_dev_t *d)
{
	uint8_t hello = HDLC_FLAG;
	int rep;

	usb_bulk_out(d, &hello, 1, g_timeout);
	rep = bsl_recv_type(d);
	if (rep != BSL_REP_VER)
		fprintf(stderr, "bsl: hello reply 0x%02x (expected VER) - continuing\n", rep);
	return bsl_cmd(d, BSL_CMD_CONNECT, NULL, 0);
}

int bsl_connect(usb_dev_t *d)
{
	bsl_set_crc(BSL_CRC16);
	return bsl_hello_connect(d);
}

/* Upload a blob to iRAM but do NOT execute it (debug: stage only). */
int bsl_stage(usb_dev_t *d, uint32_t addr, const uint8_t *blob, size_t size,
	      unsigned chunk)
{
	uint8_t arg[8];
	size_t off;

	if (chunk == 0 || chunk > 0xf000)
		chunk = 528;
	if (bsl_hello_connect(d) != 0)
		return -1;
	be32(arg, addr);
	be32(arg + 4, (uint32_t)size);
	if (bsl_cmd(d, BSL_CMD_START_DATA, arg, 8) != 0)
		return -1;
	for (off = 0; off < size; off += chunk) {
		size_t n = size - off;
		if (n > chunk) n = chunk;
		if (bsl_cmd(d, BSL_CMD_MIDST_DATA, blob + off, (int)n) != 0)
			return -1;
	}
	if (bsl_cmd(d, BSL_CMD_END_DATA, NULL, 0) != 0)
		return -1;
	return 0;
}

/* Read `len` bytes of device memory at `addr` via BSL_CMD_READ_FLASH (debug).
 * Returns bytes read (>=0), or -1 if the first exchange fails/unsupported. */
int bsl_read_mem(usb_dev_t *d, uint32_t addr, uint8_t *out, uint32_t len)
{
	uint32_t off = 0;

	if (bsl_hello_connect(d) != 0)
		return -1;
	while (off < len) {
		uint8_t arg[12], buf[2048];
		uint32_t n = len - off;
		int type, rlen = 0;

		if (n > 1024) n = 1024;
		be32(arg, addr + off);
		be32(arg + 4, n);
		be32(arg + 8, 0);
		if (bsl_send(d, BSL_CMD_READ_FLASH, arg, 12) != 0)
			return off ? (int)off : -1;
		type = bsl_recv(d, buf, sizeof(buf), &rlen);
		if (type != BSL_REP_READ_FLASH) {
			fprintf(stderr, "bsl: read_mem @0x%08x -> reply 0x%02x (expected 0x93)\n",
				addr + off, type);
			return off ? (int)off : -1;
		}
		if (rlen <= 0)
			break;
		if ((uint32_t)rlen > n) rlen = n;
		memcpy(out + off, buf, rlen);
		off += rlen;
		if ((uint32_t)rlen < n)
			break;
	}
	return (int)off;
}

#ifdef BSL_TESTHOOK
int bsl_test_frame(uint8_t *out, int type, const uint8_t *data, int len)
{
	return bsl_frame(out, type, data, len);
}
#endif

/* ---- public ---- */

int bsl_load_and_exec_entry(usb_dev_t *d, uint32_t addr, uint32_t entry,
			    const uint8_t *blob, size_t size, unsigned chunk,
			    uint32_t exec_lr_addr)
{
	uint8_t arg[8];
	int rep;
	size_t off;

	if (chunk == 0 || chunk > 0xf000)
		chunk = 528;

	/* Hello: a single raw 0x7e, expect the version banner. */
	{
		uint8_t hello = HDLC_FLAG;
		usb_bulk_out(d, &hello, 1, g_timeout);
		rep = bsl_recv_type(d);
		if (rep != BSL_REP_VER)
			fprintf(stderr,
				"bsl: hello reply 0x%02x (expected VER 0x81) - continuing\n",
				rep);
	}

	if (bsl_cmd(d, BSL_CMD_CONNECT, NULL, 0) != 0)
		return -1;

	/* Upload the payload into iRAM: START_DATA + MIDST_DATA... + END_DATA.
	 * This stages the bytes at `addr` but does NOT run them yet. */
	be32(arg, addr);
	be32(arg + 4, (uint32_t)size);
	if (bsl_cmd(d, BSL_CMD_START_DATA, arg, 8) != 0)
		return -1;

	for (off = 0; off < size; off += chunk) {
		size_t n = size - off;
		if (n > chunk)
			n = chunk;
		if (bsl_cmd(d, BSL_CMD_MIDST_DATA, blob + off, (int)n) != 0) {
			fprintf(stderr, "bsl: MIDST_DATA failed at +0x%zx\n", off);
			return -1;
		}
	}

	if (bsl_cmd(d, BSL_CMD_END_DATA, NULL, 0) != 0)
		return -1;

	if (exec_lr_addr) {
		/* Secure / CID-locked unit: BSL_CMD_EXEC_DATA would make the BootROM
		 * verify the payload's signature and reject our unsigned image. So
		 * instead of EXEC, overwrite the MIDST handler's saved LR on the
		 * BootROM stack (a second START_DATA aimed at exec_lr_addr, then an
		 * 8-byte MIDST): its `ret` then jumps straight into the payload we
		 * just uploaded, bypassing the signature check.
		 *
		 * `entry` is the jump target the caller chose: addr for our
		 * header-less DA, or addr+0x200 for a stock signed FDL (0x200 DHTB
		 * header). */
		uint8_t lr[8];
		be32(arg, exec_lr_addr);
		be32(arg + 4, 8);
		if (bsl_cmd(d, BSL_CMD_START_DATA, arg, 8) != 0)
			return -1;
		lr[0] = entry; lr[1] = entry >> 8; lr[2] = entry >> 16; lr[3] = entry >> 24;
		lr[4] = lr[5] = lr[6] = lr[7] = 0;
		if (bsl_cmd(d, BSL_CMD_MIDST_DATA, lr, 8) != 0)
			return -1;
		/* The handler returns into the payload; no EXEC needed. */
		fprintf(stderr,
			"bsl: payload staged at 0x%08x; exec_lr LR-overwrite slot 0x%x -> entry 0x%08x\n",
			addr, exec_lr_addr, entry);
		return 0;
	}

	if (bsl_cmd(d, BSL_CMD_EXEC_DATA, NULL, 0) != 0)
		return -1;

	return 0;
}

/* Convenience wrapper: entry == addr (header-less payload, e.g. our DA). */
int bsl_load_and_exec(usb_dev_t *d, uint32_t addr, const uint8_t *blob,
		      size_t size, unsigned chunk, uint32_t exec_lr_addr)
{
	return bsl_load_and_exec_entry(d, addr, addr, blob, size, chunk,
				       exec_lr_addr);
}
