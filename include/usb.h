#ifndef __USB_H__
#define __USB_H__

#include "types.h"

/* Bring up the MUSB controller as a HS bulk device and assert soft-connect.
 * Enumeration is serviced lazily by usb_poll(); returns SUCCESS. */
int usb_init(void);

/* Service pending control/SETUP and bus-reset events. Call frequently while
 * waiting; it is cheap and non-blocking. */
void usb_poll(void);

/* 1 once the host has issued SET_CONFIGURATION and bulk EPs are armed. */
int usb_configured(void);

/* Receive one bulk OUT transfer (one framed host message, terminated by a
 * short packet/ZLP) into buf. Returns the byte count, 0 if none arrived
 * within timeout_us, or <0 on controller error. Pumps usb_poll() internally
 * so bus resets are handled transparently. */
int usb_recv(uint8_t *buf, uint32_t maxlen, uint32_t timeout_us);

/* Send len bytes as one bulk IN transfer. Returns len or <0 on error. */
int usb_send(const uint8_t *buf, uint32_t len);

/* Discard any in-flight OUT transfer and re-arm the endpoint. Used by the
 * protocol layer to recover from a desync without a USB reset. */
void usb_rx_reset(void);

#endif /* __USB_H__ */
