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
 * Upload `blob` (size bytes) to iRAM `addr` and execute it.
 *   chunk        - MIDST_DATA payload size (e.g. 528).
 *   exec_lr_addr - 0 for a plain EXEC_DATA; non-zero uses the BootROM saved-LR
 *                  overwrite (needed only on secure/CID-locked units; on
 *                  SC9832E the slot is 0x4f18). Entry is `addr` itself: this
 *                  payload's _start is linked at DA_LOAD_ADDRESS and carries no
 *                  0x200 image header (unlike the stock signed FDL).
 * Returns 0 on success.
 */
int bsl_load_and_exec(usb_dev_t *d, uint32_t addr, const uint8_t *blob,
		      size_t size, unsigned chunk, uint32_t exec_lr_addr);

/* Debug: stage a blob into iRAM without executing it. Returns 0 on success. */
int bsl_stage(usb_dev_t *d, uint32_t addr, const uint8_t *blob, size_t size,
	      unsigned chunk);

/* Debug: read `len` bytes of device memory at `addr` (BSL_CMD_READ_FLASH).
 * Returns the number of bytes read, or -1 if unsupported/failed. */
int bsl_read_mem(usb_dev_t *d, uint32_t addr, uint8_t *out, uint32_t len);

#endif
