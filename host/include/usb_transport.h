/*
 * libusb transport for the Unisoc/Spreadtrum host tool. Binds the vendor interface
 * (VID 0x1782 / PID 0x4D00) presented by both the BootROM loader and our
 * running download agent, discovers the bulk IN/OUT endpoints, and offers
 * timeout-bounded bulk read/write with the high-speed ZLP terminator quirk.
 */
#ifndef USB_TRANSPORT_H
#define USB_TRANSPORT_H

#include <stdint.h>
#include <stddef.h>

#define SPRD_VID  0x1782
#define SPRD_PID  0x4d00

typedef struct usb_dev usb_dev_t;

/* Open and claim the device. Waits up to open_timeout_ms for it to appear
 * (0 = try once). Returns NULL on failure (reason printed to stderr). */
usb_dev_t *usb_open(unsigned open_timeout_ms);

/* Re-issue SET_CONFIGURATION + claim (used after the BootROM execs our DA, so
 * the agent's SET_CONFIGURATION handler arms the bulk endpoints). */
int usb_reconfigure(usb_dev_t *d);

void usb_close(usb_dev_t *d);

/* Bulk out; sends a trailing zero-length packet when len is a non-zero
 * multiple of the OUT max packet size so the device sees a clean boundary.
 * Returns bytes sent or <0. */
int usb_bulk_out(usb_dev_t *d, const void *buf, int len, unsigned timeout_ms);

/* Bulk in. Returns bytes received (may be 0 on a ZLP), or <0 on error;
 * LIBUSB_ERROR_TIMEOUT is returned as its (negative) code. */
int usb_bulk_in(usb_dev_t *d, void *buf, int maxlen, unsigned timeout_ms);

int usb_out_mps(usb_dev_t *d);

#endif
