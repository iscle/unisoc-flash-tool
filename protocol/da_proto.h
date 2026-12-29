/*
 * Shared wire-protocol definitions for the Unisoc/Spreadtrum download agent.
 *
 * Included by BOTH the device payload and the host tool, so the frame layout
 * is defined exactly once. Both ends are little-endian (ARM + x86), so the
 * packed header maps directly to the wire; CRCs are computed over raw bytes.
 *
 * Framing (design §5.1):
 *   +--------+---------+-----+--------+-------+--------+-----------+---------+--------------+
 *   | MAGIC  | version | seq | opcode | flags | length | hdr-CRC16 | payload | payload CRC32|
 *   | 4 B    | 1 B     | 2 B | 1 B    | 1 B   | 4 B    | 2 B       | 0..N B  | 4 B          |
 *   +--------+---------+-----+--------+-------+--------+-----------+---------+--------------+
 *
 * - hdr-CRC16 covers the first 13 bytes (magic..length) so `length` is trusted
 *   before any payload is read.
 * - payload-CRC32 covers the payload bytes only.
 * - Every request/response echoes `seq`.
 * - Commands are absolutely addressed ({partition, lba, count}); there is no
 *   hidden cursor, so host and device can never drift out of sync.
 */
#ifndef __DA_PROTO_H__
#define __DA_PROTO_H__

#ifdef __DA_PAYLOAD__
#include "types.h"
#else
#include <stdint.h>
#endif

#define DA_PROTO_VERSION   1

/* On-wire magic. As a little-endian u32 this is the byte sequence 'D','A','9','1'. */
#define DA_MAGIC           0x31394144u

#define DA_HDR_SIZE        15u   /* bytes up to and including hdr-CRC16   */
#define DA_HDR_CRC_COVER   13u   /* magic..length (hdr-CRC16 covers this) */
#define DA_CRC32_SIZE      4u

typedef struct __attribute__((packed)) {
	uint32_t magic;
	uint8_t  version;
	uint16_t seq;
	uint8_t  opcode;
	uint8_t  flags;
	uint32_t length;     /* payload length in bytes */
	uint16_t hdr_crc;    /* CRC16 over bytes [0..13) */
} da_hdr_t;

/* opcodes */
enum {
	DA_OP_HELLO     = 0x01,  /* identify / device info          */
	DA_OP_READ      = 0x02,  /* read blocks   (req: da_io_t)    */
	DA_OP_WRITE     = 0x03,  /* write blocks  (req: da_io_t+data)*/
	DA_OP_ERASE     = 0x04,  /* erase/trim    (req: da_io_t)    */
	DA_OP_DUMP_LOG  = 0x05,  /* fetch iRAM log ring             */
	DA_OP_PING      = 0x06,  /* liveness                        */
	DA_OP_RESYNC    = 0x07,  /* explicit resync (flush + idle)  */
	DA_OP_READ_REG  = 0x08,  /* 32-bit MMIO peek (debug)        */
	DA_OP_WRITE_REG = 0x09,  /* 32-bit MMIO poke (debug)        */
	DA_OP_RESET     = 0x0A,  /* reboot to a selectable mode     */
	DA_OP_INIT      = 0x0B,  /* initialize one peripheral (req: da_init_t) */
	DA_OP_READ_MEM  = 0x0C,  /* bulk memory/ROM read (req: da_rmem_t)      */
};

/* DA_OP_INIT request: which peripheral to bring up. Peripherals are brought up
 * on demand (not at boot) so that a hang or fault in one is isolated to its own
 * command and never prevents the DA from enumerating over USB. */
typedef struct __attribute__((packed)) { uint32_t which; } da_init_t;
enum {
	DA_INIT_PLAT = 0,  /* clocks, PMIC rails, eMMC controller gate */
	DA_INIT_EMMC = 1,  /* eMMC card identify + mode select         */
	DA_INIT_UFS  = 2,  /* UFS M-PHY/link/device-init + identify LU0 */
};

/* flags */
#define DA_FLAG_RESP   0x01   /* frame is a response                 */
#define DA_FLAG_NAK    0x02   /* response is a NAK; payload[0]=reason */
#define DA_FLAG_MORE   0x04   /* more response frames follow          */
#define DA_FLAG_LAST   0x08   /* final response frame                 */

/* NAK reason codes (payload byte 0 when DA_FLAG_NAK is set) */
enum {
	DA_NAK_NONE        = 0,
	DA_NAK_BAD_MAGIC   = 1,
	DA_NAK_BAD_HDR_CRC = 2,
	DA_NAK_BAD_CRC32   = 3,
	DA_NAK_BAD_VERSION = 4,
	DA_NAK_BAD_LENGTH  = 5,
	DA_NAK_BAD_OPCODE  = 6,
	DA_NAK_BAD_ARG     = 7,
	DA_NAK_EMMC_ERR    = 8,
	DA_NAK_NOT_READY   = 9,
	DA_NAK_TRUNCATED   = 10,
};

/* READ/WRITE/ERASE request header (WRITE is followed by count*block_size data).
 * `partition` selects an eMMC hardware partition; for UFS it is the logical
 * unit number (0 = the user LU). `count` is in block_size units, where
 * block_size is whatever the active backend reports in HELLO (512 for eMMC,
 * 4096 for the UFS user LU) -- it is NOT fixed at 512. */
typedef struct __attribute__((packed)) {
	uint8_t  partition;   /* eMMC: 0=USER 1=BOOT1 2=BOOT2 3=RPMB; UFS: LUN */
	uint8_t  rsvd[3];
	uint32_t lba;         /* starting block */
	uint32_t count;       /* number of blocks (block_size units) */
} da_io_t;

/* HELLO response payload. block_size/sec_count describe whichever storage
 * backend is currently initialized (0 before any DA_OP_INIT); the host must
 * re-read them after bringing storage up. cid/bus_width/hs are eMMC-only and
 * read 0 for UFS. */
typedef struct __attribute__((packed)) {
	uint32_t proto_version;
	uint32_t fw_version;
	uint32_t max_chunk;    /* max data bytes per frame payload */
	uint32_t block_size;   /* bytes per block: 512 eMMC, 4096 UFS LU0, 0 none */
	uint32_t sec_count;    /* total blocks (block_size units) of the active LU */
	uint32_t cid[4];       /* eMMC: raw CMD2 response words; UFS: 0 */
	uint8_t  bus_width;    /* eMMC: 1 or 8; UFS: 0 */
	uint8_t  hs;           /* eMMC: high-speed enabled; UFS: 0 */
	uint16_t rsvd;
} da_hello_t;

/* READ_REG request / response, WRITE_REG request */
typedef struct __attribute__((packed)) { uint32_t addr; }            da_rreg_t;
typedef struct __attribute__((packed)) { uint32_t value; }           da_rreg_resp_t;
typedef struct __attribute__((packed)) { uint32_t addr, value; }     da_wreg_t;
typedef struct __attribute__((packed)) { uint32_t mode; }            da_reset_t;

/* READ_MEM request: read `len` (<= DA_MAX_CHUNK) bytes from absolute address
 * `addr`. The device reads via 32-bit MMIO-safe accesses, so it works for ROM
 * (e.g. the BootROM at 0x20300000) and registers alike. Response payload = the
 * raw bytes. */
typedef struct __attribute__((packed)) { uint32_t addr, len; }       da_rmem_t;

/* RESET modes */
enum {
	DA_RESET_NORMAL   = 0,
	DA_RESET_LOADER   = 1,  /* back to BootROM download mode (best effort) */
};

#endif /* __DA_PROTO_H__ */
