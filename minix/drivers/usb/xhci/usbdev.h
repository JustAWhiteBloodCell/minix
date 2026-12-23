#ifndef _XHCI_USBDEV_H
#define _XHCI_USBDEV_H

/*
 * The USB devices of the xhci driver, and the functions that the USB
 * driver protocol (server.c) uses.
 */

#define MAX_DEVS	16
#define MAX_EPS		32		/* device context indexes 1 to 31 */
#define PAGE		4096
#define XFER_MAX	65536		/* largest bulk transfer */

struct ring {
	volatile struct xhci_trb *trb;
	phys_bytes phys;
	unsigned int enq;
	u32_t cycle;
};

/*
 * An endpoint, by its device context index (DCI): 1 is endpoint 0,
 * 2 * N is OUT endpoint N, and 2 * N + 1 is IN endpoint N.
 */
struct endpoint {
	int type;		/* EP_TYPE_*, or 0 if not configured */
	int mps;		/* maximum packet size */
	int interval;		/* bInterval */
	struct ring ring;
	phys_bytes data;	/* control: the TRB of the data stage */
	phys_bytes wait;	/* the TRB whose event ends the transfer */
	volatile int done;
	volatile int cc;	/* completion code */
	volatile unsigned int residue;	/* bytes not transferred */
};

struct usbdev {
	int used;
	int slot;
	int port;
	int speed;
	u8_t *in_ctx;		/* input context */
	phys_bytes in_phys;
	u8_t *out_ctx;		/* device context */
	phys_bytes out_phys;
	u8_t *buf;		/* data of the control transfers (PAGE) */
	phys_bytes buf_phys;
	u8_t *xbuf;		/* data of the bulk transfers (XFER_MAX) */
	phys_bytes xbuf_phys;
	struct endpoint ep[MAX_EPS];
	struct usb_device_desc desc;
	u8_t *config;		/* copy of the configuration descriptor */
	unsigned int config_len;
	int config_value;
	u32_t ifaces;		/* the interfaces for a driver (not HID) */
	endpoint_t driver;	/* the driver of the interfaces, or NONE */
	int boot_tried;		/* a boot driver had the device (server.c) */
	void *devman;		/* the devman device, or NULL */
};

extern struct usbdev devs[MAX_DEVS];

/* xhci.c */
int control_xfer(struct usbdev *dev, const struct usb_setup *setup,
	size_t *actual);
int bulk_xfer(struct usbdev *dev, int dci, size_t len, size_t *actual);

/* server.c */
void server_poll(void);
void server_attach(struct usbdev *dev);
void server_detach(struct usbdev *dev);
void server_message(message *m);

#endif /* !_XHCI_USBDEV_H */
