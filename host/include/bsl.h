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
#define BSL_REP_ACK         0x80
#define BSL_REP_VER         0x81

/*
 * Upload `blob` (size bytes) to iRAM `addr` and execute it.
 *   chunk        - MIDST_DATA payload size (e.g. 528).
 *   exec_lr_addr - 0 for a plain EXEC_DATA; non-zero uses the BootROM saved-LR
 *                  overwrite (needed only on secure/CID-locked units; on
 *                  SC9832E the slot is 0x4f18). The entry is addr + 0x200.
 * Returns 0 on success.
 */
int bsl_load_and_exec(usb_dev_t *d, uint32_t addr, const uint8_t *blob,
		      size_t size, unsigned chunk, uint32_t exec_lr_addr);

#endif
