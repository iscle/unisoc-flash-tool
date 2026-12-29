/*
 * Wire protocol + command dispatch for the Unisoc/Spreadtrum download agent.
 *
 * Design guarantees honoured here:
 *  - Stateless, absolutely-addressed commands ({partition, lba, count}).
 *  - Always recoverable without a reset: any malformed/truncated/bad-CRC or
 *    unexpected frame flushes the OUT endpoint, emits a typed NAK and returns
 *    to IDLE. All receive waits are timeout-bounded.
 *  - Self-logging via the iRAM ring (DUMP_LOG).
 *
 * Chunking policy: each READ/WRITE/ERASE frame operates on at most
 * DA_MAX_CHUNK bytes (16 blocks). The host splits large transfers and resolves
 * GPT/partition names, keeping the device minimal and every frame
 * self-contained (one framed message == one USB bulk transfer).
 */
#include "proto.h"
#include "da_proto.h"
#include "da_crc.h"
#include "config.h"
#include "common.h"
#include "usb.h"
#include "plat.h"
#include "emmc.h"
#include "ufs.h"
#include "log.h"

/* Idle receive slice: how long one usb_recv waits before we loop (and pet any
 * watchdog / service control traffic) and wait again. Not a hard limit — the
 * device waits forever for the host, in timeout-bounded slices. */
#define RX_SLICE_US   200000u   /* 200 ms */

/* One shared frame buffer. The protocol is strict request/response, so a large
 * payload is only ever inbound (WRITE) or outbound (READ), never both at once:
 * sharing one buffer (instead of separate rxbuf+txbuf) halves the high-iRAM
 * footprint. Handlers that reuse the buffer for their response first copy any
 * request fields they still need.
 *
 * iobuf stays in ordinary .bss ON PURPOSE: it is the source/target of the MUSB
 * USB DMA, and on this family the USB engine only reaches a LOW iRAM window --
 * pinning iobuf in high iRAM made USB DMA silently fail (DA enumerates but HELLO
 * times out; see ums9230 soc.h). .bss is in the proven-reachable low region. So
 * a larger DA_MAX_CHUNK is bounded by what fits below the iRAM ceiling (the
 * per-SoC DA_IRAM_HARD_CEIL linker ASSERT enforces it), not grown out of .bss. */
_Static_assert(DA_MAX_FRAME >= DA_HDR_SIZE + sizeof(da_io_t) + DA_MAX_CHUNK
		       + DA_CRC32_SIZE,
	       "DA_MAX_FRAME too small for a full WRITE chunk");
static uint8_t iobuf[DA_MAX_FRAME]  __attribute__((aligned(64)));
static uint8_t *const rxbuf = iobuf;
static uint8_t *const txbuf = iobuf;

/*
 * Block staging buffer for eMMC transfers (DA_EMMC_STAGE bytes).
 *
 * On sc9832e the eMMC SDMA master can only reach the LOW iRAM window (verified
 * on hardware: block-DMA writes below 0x5000 land, 0x5000+ never do). The DA
 * image loads at 0x5000, so an ordinary .bss array would sit in the unreachable
 * region and every read would come back as stale zeros. That SoC therefore
 * pins the buffer at a fixed address in the reachable window via DA_DMABUF_ADDR
 * (soc.h). A SoC that does not define it gets an ordinary aligned .bss buffer.
 *
 * ums9230 also defines DA_DMABUF_ADDR, but for a different reason and it is
 * UNUSED there: the UFS READ/WRITE path below bounces straight through iobuf
 * (the UFS driver's own s_data bounce handles DMA coherency), so dmabuf
 * is only ever touched by the eMMC path -- which this UFS-only unit never takes.
 * Parking it at a fixed high address simply keeps it out of low .bss, freeing
 * that USB-DMA-reachable region for a larger iobuf. No USB- or UFS-DMA buffer
 * lives in the high window; dmabuf there is an untouched park.
 */
#ifdef DA_DMABUF_ADDR
static uint8_t *const dmabuf = (uint8_t *)(uintptr_t)DA_DMABUF_ADDR;
#else
static uint8_t dmabuf[DA_EMMC_STAGE] __attribute__((aligned(64)));
#endif

/*
 * Storage abstraction.
 *
 * A qogirl6 board is EITHER eMMC or UFS (the strap at BOOT_STORAGE_STRAP_REG
 * selects which; the host reads it and issues the matching DA_INIT). Only one
 * backend is ever active at a time; it is selected by whichever storage INIT
 * last succeeded, and READ/WRITE/HELLO route to it through this layer. The key
 * difference the layer hides is the logical block size: 512 for eMMC, but 4096
 * for the UFS user LU -- so everything downstream works in s_block_size units,
 * never a hard-coded 512. `unit` is the eMMC partition or the UFS LUN.
 */
enum { STOR_NONE = 0, STOR_EMMC, STOR_UFS };
static int      s_storage = STOR_NONE;
static uint32_t s_block_size;        /* bytes per block of the active backend */

static int stor_read(uint32_t unit, uint32_t lba, uint32_t count, uint8_t *buf)
{
	switch (s_storage) {
	case STOR_EMMC: return emmc_read(unit, lba, count, buf);
	case STOR_UFS:  return ufs_read(unit, lba, count, buf);
	default:        return ERROR;
	}
}

static int stor_write(uint32_t unit, uint32_t lba, uint32_t count,
		      const uint8_t *buf)
{
	switch (s_storage) {
	case STOR_EMMC: return emmc_write(unit, lba, count, buf);
	case STOR_UFS:  return ufs_write(unit, lba, count, buf);
	default:        return ERROR;
	}
}

void proto_init(void)
{
	/* nothing persistent yet */
}

/* Assemble and transmit a response frame. If `payload` is NULL the caller has
 * already placed `len` payload bytes at txbuf+DA_HDR_SIZE. */
static int send_resp(uint16_t seq, uint8_t opcode, uint8_t flags,
		     const void *payload, uint32_t len)
{
	da_hdr_t *h = (da_hdr_t *)txbuf;
	uint32_t crc32;

	if (len > DA_MAX_FRAME - DA_HDR_SIZE - DA_CRC32_SIZE)
		len = DA_MAX_FRAME - DA_HDR_SIZE - DA_CRC32_SIZE;

	h->magic   = DA_MAGIC;
	h->version = DA_PROTO_VERSION;
	h->seq     = seq;
	h->opcode  = opcode;
	h->flags   = flags;
	h->length  = len;
	h->hdr_crc = da_crc16(txbuf, DA_HDR_CRC_COVER);

	if (payload && payload != (txbuf + DA_HDR_SIZE))
		memcpy(txbuf + DA_HDR_SIZE, payload, len);

	crc32 = da_crc32(txbuf + DA_HDR_SIZE, len);
	memcpy(txbuf + DA_HDR_SIZE + len, &crc32, DA_CRC32_SIZE);

	return usb_send(txbuf, DA_HDR_SIZE + len + DA_CRC32_SIZE);
}

static void send_nak(uint16_t seq, uint8_t opcode, uint8_t reason)
{
	uint8_t r = reason;
	LOG("proto: NAK seq=%u op=%02x reason=%u\n", seq, opcode, reason);
	usb_rx_reset();                 /* flush any desync before replying */
	send_resp(seq, opcode, DA_FLAG_RESP | DA_FLAG_NAK, &r, 1);
}

static void send_ack(uint16_t seq, uint8_t opcode)
{
	send_resp(seq, opcode, DA_FLAG_RESP | DA_FLAG_LAST, NULL, 0);
}

/* Find DA_MAGIC in buf[0..n) and return its offset, or -1. Lets us re-align
 * the byte stream after a desync (design "MAGIC rescan"). */
static int find_magic(const uint8_t *buf, int n)
{
	const uint32_t m = DA_MAGIC;
	int i;
	for (i = 0; i + 4 <= n; i++) {
		if (buf[i] == (uint8_t)(m & 0xff) &&
		    buf[i + 1] == (uint8_t)((m >> 8) & 0xff) &&
		    buf[i + 2] == (uint8_t)((m >> 16) & 0xff) &&
		    buf[i + 3] == (uint8_t)((m >> 24) & 0xff))
			return i;
	}
	return -1;
}

/* ---- command handlers ---- */

static void do_hello(uint16_t seq)
{
	da_hello_t *hi = (da_hello_t *)(txbuf + DA_HDR_SIZE);

	hi->proto_version = DA_PROTO_VERSION;
	hi->fw_version    = 0x00010000u;    /* 1.0.0 */
	hi->max_chunk     = DA_MAX_CHUNK;
	hi->cid[0] = hi->cid[1] = hi->cid[2] = hi->cid[3] = 0;
	hi->bus_width = 0;
	hi->hs = 0;
	hi->rsvd = 0;

	/* Report the active backend's geometry. Before any storage INIT both are
	 * 0; the host re-reads HELLO after INIT to pick up the real block size. */
	if (s_storage == STOR_UFS) {
		const ufs_info_t *ui = ufs_get_info();

		hi->block_size = ui ? ui->block_size : 0;
		hi->sec_count  = ui ? ui->block_count : 0;
	} else {
		const emmc_info_t *mi = emmc_get_info();

		hi->block_size = mi->block_size;
		hi->sec_count  = mi->sec_count;
		hi->cid[0] = mi->cid[0]; hi->cid[1] = mi->cid[1];
		hi->cid[2] = mi->cid[2]; hi->cid[3] = mi->cid[3];
		hi->bus_width = mi->bus_width;
		hi->hs = mi->hs;
	}

	send_resp(seq, DA_OP_HELLO, DA_FLAG_RESP | DA_FLAG_LAST, NULL,
		  sizeof(*hi));
}

/* Bring up one peripheral on demand. Each init is reached only by its own
 * command, so a hang faults just this request (the DA stays enumerated and
 * DUMP_LOG still works) and the host sees exactly which stage stalled. */
static void do_init(uint16_t seq, const uint8_t *payload, uint32_t plen)
{
	const da_init_t *in = (const da_init_t *)payload;
	int rc;

	if (plen < sizeof(*in)) { send_nak(seq, DA_OP_INIT, DA_NAK_BAD_LENGTH); return; }

	switch (in->which) {
	case DA_INIT_PLAT:
		LOG("proto: INIT plat begin\n");
		plat_bringup();
		LOG("proto: INIT plat done\n");
		send_ack(seq, DA_OP_INIT);
		break;
	case DA_INIT_EMMC:
#if defined(EMMC_SDMA_UNVERIFIED) && EMMC_SDMA_UNVERIFIED
		/* On this SoC dmabuf (the eMMC SDMA staging buffer) is parked in the
		 * high iRAM window to free low .bss for the UFS layout, but the eMMC
		 * SDMA master's reach there is unproven (USB DMA is known to fail at
		 * that window). Refuse rather than risk silent read/write corruption
		 * on an untested eMMC board; lift this once eMMC is hardware-tested. */
		LOG("proto: eMMC unsupported on this SoC "
		    "(dmabuf SDMA reachability untested)\n");
		send_nak(seq, DA_OP_INIT, DA_NAK_BAD_ARG);
		return;
#else
		LOG("proto: INIT emmc begin\n");
		rc = emmc_init();
		LOG("proto: INIT emmc rc=%d\n", rc);
		if (rc != SUCCESS) { send_nak(seq, DA_OP_INIT, DA_NAK_EMMC_ERR); return; }
		s_storage = STOR_EMMC;
		s_block_size = emmc_get_info()->block_size;
		send_ack(seq, DA_OP_INIT);
		break;
#endif
	case DA_INIT_UFS:
		LOG("proto: INIT ufs begin\n");
		rc = ufs_init();
		LOG("proto: INIT ufs rc=%d\n", rc);
		if (rc != SUCCESS) { send_nak(seq, DA_OP_INIT, DA_NAK_EMMC_ERR); return; }
		s_storage = STOR_UFS;
		s_block_size = ufs_get_info()->block_size;
		send_ack(seq, DA_OP_INIT);
		break;
	default:
		send_nak(seq, DA_OP_INIT, DA_NAK_BAD_ARG);
		break;
	}
}

/* Blocks per staging transfer, for the active block size. Bounded to
 * DA_EMMC_STAGE bytes: that is the eMMC dmabuf size, and also the UFS driver's
 * uncached SCSI bounce (s_data) size, so the chunk is always moved in pieces no
 * larger than either. A chunk that exceeds one stage loops. */
static uint32_t stage_blocks(void)
{
	return s_block_size ? (DA_EMMC_STAGE / s_block_size) : 0;
}

static void do_read(uint16_t seq, const uint8_t *payload, uint32_t plen)
{
	da_io_t io;                 /* copied out: the response reuses this buffer */
	uint32_t bytes, done, stage;
	uint8_t *dst;

	if (plen < sizeof(da_io_t)) { send_nak(seq, DA_OP_READ, DA_NAK_BAD_LENGTH); return; }
	if (s_storage == STOR_NONE) { send_nak(seq, DA_OP_READ, DA_NAK_NOT_READY); return; }
	io = *(const da_io_t *)payload;
	stage = stage_blocks();
	if (io.count == 0 || stage == 0 ||
	    io.count > DA_MAX_CHUNK / s_block_size) {   /* no 32-bit overflow */
		send_nak(seq, DA_OP_READ, DA_NAK_BAD_ARG); return;
	}
	bytes = io.count * s_block_size;
	dst = txbuf + DA_HDR_SIZE;

	/* Fill the USB payload in staging-size pieces. UFS reads straight into the
	 * outbound buffer (the UFS driver bounces through its own s_data buffer,
	 * so iobuf never needs to be DMA-reachable by the storage master). eMMC must
	 * stage through dmabuf's low SDMA window, then copy up. */
	for (done = 0; done < io.count; ) {
		uint32_t n = io.count - done;
		uint8_t *into;

		if (n > stage)
			n = stage;
		into = (s_storage == STOR_UFS)
			       ? dst + (size_t)done * s_block_size
			       : dmabuf;
		if (stor_read(io.partition, io.lba + done, n, into) != SUCCESS) {
			send_nak(seq, DA_OP_READ, DA_NAK_EMMC_ERR); return;
		}
		if (s_storage != STOR_UFS)
			memcpy(dst + (size_t)done * s_block_size, dmabuf,
			       (size_t)n * s_block_size);
		done += n;
	}
	send_resp(seq, DA_OP_READ, DA_FLAG_RESP | DA_FLAG_LAST, NULL, bytes);
}

static void do_write(uint16_t seq, const uint8_t *payload, uint32_t plen)
{
	da_io_t io;
	uint32_t bytes, done, stage;
	const uint8_t *src;

	if (plen < sizeof(da_io_t)) { send_nak(seq, DA_OP_WRITE, DA_NAK_BAD_LENGTH); return; }
	if (s_storage == STOR_NONE) { send_nak(seq, DA_OP_WRITE, DA_NAK_NOT_READY); return; }
	io = *(const da_io_t *)payload;
	stage = stage_blocks();
	if (io.count == 0 || stage == 0 ||
	    io.count > DA_MAX_CHUNK / s_block_size) {   /* no 32-bit overflow */
		send_nak(seq, DA_OP_WRITE, DA_NAK_BAD_ARG); return;
	}
	bytes = io.count * s_block_size;
	if (plen < sizeof(da_io_t) + bytes) {
		send_nak(seq, DA_OP_WRITE, DA_NAK_TRUNCATED); return;
	}
	src = payload + sizeof(da_io_t);   /* stays valid: ack is built only after */

	/* UFS writes straight from the inbound buffer (its driver bounces through
	 * its s_data bounce); eMMC stages through dmabuf's low SDMA window. */
	for (done = 0; done < io.count; ) {
		uint32_t n = io.count - done;
		const uint8_t *from;

		if (n > stage)
			n = stage;
		if (s_storage == STOR_UFS) {
			from = src + (size_t)done * s_block_size;
		} else {
			memcpy(dmabuf, src + (size_t)done * s_block_size,
			       (size_t)n * s_block_size);
			from = dmabuf;
		}
		if (stor_write(io.partition, io.lba + done, n, from) != SUCCESS) {
			send_nak(seq, DA_OP_WRITE, DA_NAK_EMMC_ERR); return;
		}
		done += n;
	}
	send_ack(seq, DA_OP_WRITE);
}

static void do_erase(uint16_t seq, const uint8_t *payload, uint32_t plen)
{
	const da_io_t *io = (const da_io_t *)payload;

	if (plen < sizeof(da_io_t)) { send_nak(seq, DA_OP_ERASE, DA_NAK_BAD_LENGTH); return; }
	if (io->count == 0) { send_nak(seq, DA_OP_ERASE, DA_NAK_BAD_ARG); return; }

	/* Erase is eMMC-only; UFS UNMAP is not implemented. */
	if (s_storage != STOR_EMMC) { send_nak(seq, DA_OP_ERASE, DA_NAK_NOT_READY); return; }

	if (emmc_erase(io->partition, io->lba, io->count) != SUCCESS) {
		send_nak(seq, DA_OP_ERASE, DA_NAK_EMMC_ERR); return;
	}
	send_ack(seq, DA_OP_ERASE);
}

static void do_dump_log(uint16_t seq)
{
	uint32_t n = log_snapshot(txbuf + DA_HDR_SIZE, DA_MAX_CHUNK);
	send_resp(seq, DA_OP_DUMP_LOG, DA_FLAG_RESP | DA_FLAG_LAST, NULL, n);
}

static void do_read_reg(uint16_t seq, const uint8_t *payload, uint32_t plen)
{
	const da_rreg_t *r = (const da_rreg_t *)payload;
	da_rreg_resp_t resp;

	if (plen < sizeof(*r)) { send_nak(seq, DA_OP_READ_REG, DA_NAK_BAD_LENGTH); return; }
	resp.value = readl_safe(r->addr);
	send_resp(seq, DA_OP_READ_REG, DA_FLAG_RESP | DA_FLAG_LAST, &resp, sizeof(resp));
}

/* Bulk memory/ROM read. Reads len (<= DA_MAX_CHUNK) bytes from an absolute
 * address straight into the outbound frame, using fault-tolerant 32-bit reads
 * (readl_safe) so it is safe over ROM, registers and unmapped holes alike --
 * the natural way to dump the BootROM (0x20300000) or any MMIO window. */
static void do_read_mem(uint16_t seq, const uint8_t *payload, uint32_t plen)
{
	da_rmem_t rm;
	uint32_t i, len;
	uint8_t *dst = txbuf + DA_HDR_SIZE;

	if (plen < sizeof(rm)) { send_nak(seq, DA_OP_READ_MEM, DA_NAK_BAD_LENGTH); return; }
	rm = *(const da_rmem_t *)payload;
	len = rm.len;
	if (len == 0 || len > DA_MAX_CHUNK) { send_nak(seq, DA_OP_READ_MEM, DA_NAK_BAD_ARG); return; }

	for (i = 0; i + 4 <= len; i += 4) {
		uint32_t w = readl_safe(rm.addr + i);
		memcpy(dst + i, &w, 4);     /* LE target: byte order preserved */
	}
	if (i < len) {                      /* unaligned tail (<4 bytes) */
		uint32_t w = readl_safe(rm.addr + i);
		memcpy(dst + i, &w, len - i);
	}
	send_resp(seq, DA_OP_READ_MEM, DA_FLAG_RESP | DA_FLAG_LAST, NULL, len);
}

static void do_write_reg(uint16_t seq, const uint8_t *payload, uint32_t plen)
{
	const da_wreg_t *w = (const da_wreg_t *)payload;

	if (plen < sizeof(*w)) { send_nak(seq, DA_OP_WRITE_REG, DA_NAK_BAD_LENGTH); return; }
	writel(w->value, w->addr);
	send_ack(seq, DA_OP_WRITE_REG);
}

static void do_reset(uint16_t seq, const uint8_t *payload, uint32_t plen)
{
	uint32_t mode = DA_RESET_NORMAL;
	if (plen >= sizeof(da_reset_t))
		mode = ((const da_reset_t *)payload)->mode;

	send_ack(seq, DA_OP_RESET);
	LOG("proto: RESET mode=%u requested\n", mode);

	/*
	 * A clean SoC reset requires the PMIC/WDG, whose base/owner the design
	 * flags as unconfirmed on this unit, so we do not poke an unverified
	 * watchdog. We quiesce and halt; the host can power-cycle the device
	 * (which re-enters BootROM download mode). Honest and safe.
	 */
	mdelay(10);
#ifndef DA_PROTO_TESTHOOK
	for (;;)
		__asm__ volatile("wfe");
#endif
}

/* ---- one message ---- */

static void handle_frame(int n)
{
	da_hdr_t *h;
	uint16_t seq;
	uint8_t  op;
	uint32_t length, crc_calc, crc_wire;
	const uint8_t *payload;
	int off;

	if (n < (int)(DA_HDR_SIZE + DA_CRC32_SIZE)) {
		send_nak(0, 0, DA_NAK_TRUNCATED);
		return;
	}

	/* Re-align to MAGIC if the transfer did not start on it. */
	h = (da_hdr_t *)rxbuf;
	if (h->magic != DA_MAGIC) {
		off = find_magic(rxbuf, n);
		if (off < 0) { send_nak(0, 0, DA_NAK_BAD_MAGIC); return; }
		memmove(rxbuf, rxbuf + off, (size_t)(n - off));
		n -= off;
		if (n < (int)(DA_HDR_SIZE + DA_CRC32_SIZE)) {
			send_nak(0, 0, DA_NAK_TRUNCATED); return;
		}
	}

	seq = h->seq;
	op  = h->opcode;

	if (da_crc16(rxbuf, DA_HDR_CRC_COVER) != h->hdr_crc) {
		send_nak(seq, op, DA_NAK_BAD_HDR_CRC); return;
	}
	if (h->version != DA_PROTO_VERSION) {
		send_nak(seq, op, DA_NAK_BAD_VERSION); return;
	}

	length = h->length;
	if (length > DA_MAX_FRAME - DA_HDR_SIZE - DA_CRC32_SIZE) {
		send_nak(seq, op, DA_NAK_BAD_LENGTH); return;
	}
	if (n < (int)(DA_HDR_SIZE + length + DA_CRC32_SIZE)) {
		send_nak(seq, op, DA_NAK_TRUNCATED); return;
	}

	payload = rxbuf + DA_HDR_SIZE;
	crc_calc = da_crc32(payload, length);
	memcpy(&crc_wire, payload + length, DA_CRC32_SIZE);
	if (crc_calc != crc_wire) {
		send_nak(seq, op, DA_NAK_BAD_CRC32); return;
	}

	switch (op) {
	case DA_OP_HELLO:     do_hello(seq); break;
	case DA_OP_READ:      do_read(seq, payload, length); break;
	case DA_OP_WRITE:     do_write(seq, payload, length); break;
	case DA_OP_ERASE:     do_erase(seq, payload, length); break;
	case DA_OP_DUMP_LOG:  do_dump_log(seq); break;
	case DA_OP_PING:      send_ack(seq, DA_OP_PING); break;
	case DA_OP_RESYNC:    usb_rx_reset(); send_ack(seq, DA_OP_RESYNC); break;
	case DA_OP_READ_REG:  do_read_reg(seq, payload, length); break;
	case DA_OP_READ_MEM:  do_read_mem(seq, payload, length); break;
	case DA_OP_WRITE_REG: do_write_reg(seq, payload, length); break;
	case DA_OP_RESET:     do_reset(seq, payload, length); break;
	case DA_OP_INIT:      do_init(seq, payload, length); break;
	default:              send_nak(seq, op, DA_NAK_BAD_OPCODE); break;
	}
}

#ifdef DA_PROTO_TESTHOOK
/* Test-only: inject a raw received frame of n bytes and run one dispatch.
 * Lets a host-side harness exercise the real validate/dispatch/response code
 * against mock usb/emmc/log, with no hardware. Not built into the payload. */
void proto_test_inject(const uint8_t *p, int n)
{
	memcpy(rxbuf, p, (size_t)n);
	handle_frame(n);
}
uint8_t *proto_test_rxbuf(void) { return rxbuf; }
#endif

void proto_run(void)
{
	LOG("proto: dispatch loop up (max_chunk=%u)\n", DA_MAX_CHUNK);
	for (;;) {
		int n = usb_recv(rxbuf, DA_MAX_FRAME, RX_SLICE_US);
		if (n > 0)
			handle_frame(n);
		else if (n < 0)
			usb_rx_reset();   /* controller hiccup: re-arm, stay idle */
		/* n == 0: idle slice elapsed, loop and wait again */
	}
}
