/*
 * Stock Spreadtrum/Unisoc BSL BootROM loader protocol (stage 0).
 *
 * HDLC-ish framing (0x7e delimiters, 0x7d escape), big-endian u16 type/size,
 * trailing big-endian u16 checksum. During the BootROM stage the checksum is
 * CRC-16/XMODEM (poly 0x1021); that is all we need to upload + exec our DA.
 */
#ifndef BSL_H
#define BSL_H

#include "usb_transport.h"
#include <stdint.h>
#include <stddef.h>

/* BSL commands / responses (from the vendor spd_cmd.h) */
#define BSL_CMD_CONNECT     0x00
#define BSL_CMD_START_DATA  0x01
#define BSL_CMD_MIDST_DATA  0x02
#define BSL_CMD_END_DATA    0x03
#define BSL_CMD_EXEC_DATA   0x04
#define BSL_CMD_READ_FLASH  0x06   /* read memory/flash (addr,len,off) */
#define BSL_REP_ACK         0x80
#define BSL_REP_VER         0x81
#define BSL_REP_READ_FLASH  0x93

/*
 * Packet checksum mode. The BootROM ("acts as RomCode") validates USB packets
 * with CRC-16/XMODEM; the stock FDL1, once running, validates them with the
 * Spreadtrum 16-bit one's-complement frame sum (frm_chk) instead. Select the
 * right one for the stage you are talking to before issuing commands.
 *   BSL_CRC16  - BootROM stage (default)
 *   BSL_FRMCHK - stock FDL1 stage (FDL1 -> FDL2 transfer)
 */
typedef enum { BSL_CRC16 = 0, BSL_FRMCHK = 1 } bsl_crc_mode_t;
void bsl_set_crc(bsl_crc_mode_t mode);

/* Set the per-transfer timeout in ms (0 restores the 3000ms default). Lower it
 * for tight connect-retry polling so each silent attempt returns quickly. */
void bsl_set_timeout(unsigned ms);

/*
 * Upload `blob` (size bytes) to `addr` and execute it, jumping to `entry`.
 *   chunk        - MIDST_DATA payload size (e.g. 528).
 *   exec_lr_addr - 0 for a plain EXEC_DATA (the receiving loader decides the
 *                  entry, e.g. by parsing an image header); non-zero uses the
 *                  saved-LR overwrite and jumps straight to `entry` (needed on
 *                  secure/CID-locked units; on SC9832E the BootROM slot is
 *                  0x4f18). Use `entry` = `addr` + 0x200 for a stock signed
 *                  FDL image (0x200 DHTB header); `entry` = `addr` for our
 *                  header-less DA.
 * Returns 0 on success.
 */
int bsl_load_and_exec_entry(usb_dev_t *d, uint32_t addr, uint32_t entry,
			    const uint8_t *blob, size_t size, unsigned chunk,
			    uint32_t exec_lr_addr);

/* Convenience wrapper: entry == addr (header-less payload). */
int bsl_load_and_exec(usb_dev_t *d, uint32_t addr, const uint8_t *blob,
		      size_t size, unsigned chunk, uint32_t exec_lr_addr);

/* Liveness probe: send HELLO and a CONNECT, return 0 only if the device ACKs
 * the CONNECT (i.e. the BootROM BSL is actually answering). Read-only. */
int bsl_connect(usb_dev_t *d);

/* Debug: stage a blob into iRAM without executing it. Returns 0 on success. */
int bsl_stage(usb_dev_t *d, uint32_t addr, const uint8_t *blob, size_t size,
	      unsigned chunk);

/* Debug: read `len` bytes of device memory at `addr` (BSL_CMD_READ_FLASH).
 * Returns the number of bytes read, or -1 if unsupported/failed. */
int bsl_read_mem(usb_dev_t *d, uint32_t addr, uint8_t *out, uint32_t len);

#endif
