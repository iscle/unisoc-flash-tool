#include "usb_transport.h"

#include <libusb-1.0/libusb.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

struct usb_dev {
	libusb_context *ctx;
	libusb_device_handle *h;
	int iface;
	unsigned char ep_in;
	unsigned char ep_out;
	int in_mps;
	int out_mps;
};

static int find_endpoints(struct usb_dev *d)
{
	libusb_device *dev = libusb_get_device(d->h);
	struct libusb_config_descriptor *cfg;
	int rc, i, e;

	rc = libusb_get_active_config_descriptor(dev, &cfg);
	if (rc != 0 && libusb_get_config_descriptor(dev, 0, &cfg) != 0)
		return -1;

	d->ep_in = d->ep_out = 0;
	for (i = 0; i < cfg->bNumInterfaces; i++) {
		const struct libusb_interface_descriptor *id =
			&cfg->interface[i].altsetting[0];
		int found = 0;
		for (e = 0; e < id->bNumEndpoints; e++) {
			const struct libusb_endpoint_descriptor *ep =
				&id->endpoint[e];
			if ((ep->bmAttributes & 0x3) != LIBUSB_TRANSFER_TYPE_BULK)
				continue;
			if (ep->bEndpointAddress & 0x80) {
				d->ep_in = ep->bEndpointAddress;
				d->in_mps = ep->wMaxPacketSize;
			} else {
				d->ep_out = ep->bEndpointAddress;
				d->out_mps = ep->wMaxPacketSize;
			}
			found = 1;
		}
		if (found && d->ep_in && d->ep_out) {
			d->iface = id->bInterfaceNumber;
			break;
		}
	}
	libusb_free_config_descriptor(cfg);
	return (d->ep_in && d->ep_out) ? 0 : -1;
}

static int claim(struct usb_dev *d)
{
	int rc, tries;

	int cfg = -1;

	/* The BootROM enumerates already in configuration 1. Re-issuing
	 * SET_CONFIGURATION / SET_INTERFACE to it is redundant and, on this unit,
	 * the control request is not answered -- the kernel URB then blocks
	 * uninterruptibly (process state D in usb_start_wait_urb). So only set the
	 * configuration if the device is NOT already in it; enumeration has already
	 * armed the vendor bulk endpoints. */
	rc = libusb_get_configuration(d->h, &cfg);
	if (rc != 0 || cfg != 1) {
		for (tries = 0; tries < 20; tries++) {
			rc = libusb_set_configuration(d->h, 1);
			if (rc == 0 || rc == LIBUSB_ERROR_BUSY)
				break;
			usleep(100000);
		}
	}

	if (libusb_kernel_driver_active(d->h, 0) == 1)
		libusb_detach_kernel_driver(d->h, 0);

	if (find_endpoints(d) != 0) {
		fprintf(stderr, "usb: no bulk endpoints found\n");
		return -1;
	}

	for (tries = 0; tries < 20; tries++) {
		rc = libusb_claim_interface(d->h, d->iface);
		if (rc == 0)
			break;
		usleep(100000);
	}
	if (rc != 0) {
		fprintf(stderr, "usb: claim_interface(%d): %s\n", d->iface,
			libusb_error_name(rc));
		return -1;
	}

	/* Arm the vendor bulk endpoints. The stock libusb_set_interface_alt_setting
	 * uses the kernel's own (long, uninterruptible) control path which wedges on
	 * this BootROM; issue SET_INTERFACE as a RAW control transfer with a bounded
	 * timeout instead, best-effort. (bmRequestType 0x01 = standard, interface;
	 * bRequest 11 = SET_INTERFACE; wValue 0 = alt 0; wIndex = interface.) */
	(void)libusb_control_transfer(d->h, 0x01, 11, 0, d->iface, NULL, 0, 200);

	/* Best-effort CDC SET_CONTROL_LINE_STATE (DTR), short bounded timeout.
	 * This BootROM answers neither request (stage-0 BSL works without them),
	 * so keep the timeout small to not slow connect-retry polling. */
	(void)libusb_control_transfer(d->h, 0x21, 34, 0x601, 0, NULL, 0, 200);
	return 0;
}

usb_dev_t *usb_open(unsigned open_timeout_ms)
{
	struct usb_dev *d = calloc(1, sizeof(*d));
	unsigned waited = 0;

	if (!d)
		return NULL;
	if (libusb_init(&d->ctx) != 0) {
		fprintf(stderr, "usb: libusb_init failed\n");
		free(d);
		return NULL;
	}

	for (;;) {
		d->h = libusb_open_device_with_vid_pid(d->ctx, SPRD_VID, SPRD_PID);
		if (d->h)
			break;
		if (waited >= open_timeout_ms) {
			fprintf(stderr,
				"usb: device %04x:%04x not found (is it in download mode?)\n",
				SPRD_VID, SPRD_PID);
			libusb_exit(d->ctx);
			free(d);
			return NULL;
		}
		usleep(100000);
		waited += 100;
	}

	if (claim(d) != 0) {
		usb_close(d);
		return NULL;
	}
	return d;
}

int usb_reconfigure(usb_dev_t *d)
{
	libusb_release_interface(d->h, d->iface);
	return claim(d);
}

void usb_close(usb_dev_t *d)
{
	if (!d)
		return;
	if (d->h) {
		libusb_release_interface(d->h, d->iface);
		libusb_close(d->h);
	}
	if (d->ctx)
		libusb_exit(d->ctx);
	free(d);
}

int usb_bulk_out(usb_dev_t *d, const void *buf, int len, unsigned timeout_ms)
{
	int sent = 0, rc;

	rc = libusb_bulk_transfer(d->h, d->ep_out, (unsigned char *)buf, len,
				  &sent, timeout_ms);
	if (rc != 0)
		return rc;

	/* HS ZLP terminator when len is a non-zero multiple of max packet. */
	if (len > 0 && d->out_mps > 0 && (len % d->out_mps) == 0) {
		int z = 0;
		libusb_bulk_transfer(d->h, d->ep_out, (unsigned char *)buf, 0,
				     &z, timeout_ms);
	}
	return sent;
}

int usb_bulk_in(usb_dev_t *d, void *buf, int maxlen, unsigned timeout_ms)
{
	int got = 0, rc;

	rc = libusb_bulk_transfer(d->h, d->ep_in, (unsigned char *)buf, maxlen,
				  &got, timeout_ms);
	if (rc != 0)
		return rc;
	return got;
}

int usb_out_mps(usb_dev_t *d)
{
	return d->out_mps;
}
