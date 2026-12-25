/*
 * The USB driver protocol of libusb (<minix/usb.h>), for the interfaces of
 * a device that the xhci driver does not serve itself.
 *
 * 1. The xhci driver adds the device and its interfaces to devman. devman
 *    starts after the xhci driver at boot, thus server_poll() adds the
 *    devices when the tree of devman exists.
 * 2. devmand finds a driver for an interface (/etc/devmand), and starts it
 *    with the devman ID of the interface. RS asks devman to bind the
 *    driver, and devman asks the xhci driver (bind_cb()).
 * 3. The driver sends USB_RQ_INIT. The xhci driver replies, and sends
 *    USB_ANNOUCE_DEV with the ID of the device and its interfaces.
 * 4. For each transfer, the driver sends USB_RQ_SEND_URB with a grant for
 *    the URB. The xhci driver replies with the ID of the URB, does the
 *    transfer, copies the URB back, and sends USB_COMPLETE_URB.
 * 5. When the device goes, the xhci driver sends USB_WITHDRAW_DEV and
 *    removes the device from devman. devmand then stops the driver.
 *
 * The boot RAM disk starts usb_storage for the disk with the root file
 * system before devman runs (minix/drivers/storage/ramdisk/rc). This "boot
 * driver" sends USB_RQ_INIT without a bind of devman. The xhci driver gives
 * it the mass storage device on the lowest port that no earlier boot driver
 * had, now or when such a device comes. If that disk is not the root disk,
 * the RAM disk stops the boot driver and starts a new one: the device of the
 * stopped driver is free again. devman does not get the device of a boot
 * driver.
 *
 * The transfers are synchronous, thus there is no URB to cancel. The
 * direction of a URB has the values of DDEkit: 1 is IN.
 */

#include <minix/drivers.h>
#include <minix/devman.h>
#include <minix/usb.h>
#include <minix/ds.h>
#include <stddef.h>

#include "xhci.h"
#include "usbdev.h"

#define URB_DIR_IN	1	/* DDEKIT_USB_IN */

#define UICLASS_MASS	0x08	/* the mass storage interface class */

static int devman_up;		/* devman_init() was done */
static endpoint_t boot_driver = NONE;	/* the last boot driver */
static unsigned int next_urb_id = 1;

static struct usbdev *
dev_of_id(int id)
{
	if (id < 0 || id >= MAX_DEVS || !devs[id].used)
		return NULL;
	return &devs[id];
}

static struct usbdev *
dev_of_driver(endpoint_t ep)
{
	int i;

	for (i = 0; i < MAX_DEVS; i++)
		if (devs[i].used && devs[i].ifaces != 0 &&
		    devs[i].driver == ep)
			return &devs[i];
	return NULL;
}

/*
 * devman binds a driver to an interface of a device, or to the device. One
 * driver serves all the interfaces of a device.
 */
static int
bind_cb(struct devman_usb_bind_cb_data *data, endpoint_t ep)
{
	struct usbdev *dev;

	if (data == NULL || (dev = dev_of_id(data->dev_id)) == NULL)
		return ENODEV;
	dev->driver = ep;
	return OK;
}

static int
unbind_cb(struct devman_usb_bind_cb_data *data, endpoint_t ep)
{
	struct usbdev *dev;

	if (data == NULL || (dev = dev_of_id(data->dev_id)) == NULL)
		return ENODEV;
	if (dev->driver == ep)
		dev->driver = NONE;
	return OK;
}

/*
 * Add a device and its interfaces for drivers to devman.
 */
static void
add_to_devman(struct usbdev *dev)
{
	struct devman_usb_dev *udev;
	unsigned int off;
	u8_t *d;
	int n = 0;

	udev = devman_usb_device_new(dev - devs);
	udev->desc = (usb_device_descriptor_t *)&dev->desc;
	udev->configuration = dev->config_value;
	udev->manufacturer = NULL;
	udev->product = NULL;
	udev->serial = NULL;
	for (off = 0; off + 2 <= dev->config_len && dev->config[off] >= 2;
	    off += dev->config[off]) {
		d = &dev->config[off];
		if (d[1] == UDESC_INTERFACE && d[0] >= 9 && d[3] == 0 &&
		    d[2] < 32 && (dev->ifaces & (1U << d[2])) && n < 32)
			udev->interfaces[n++].desc =
			    (usb_interface_descriptor_t *)d;
	}
	udev->intf_count = n;
	if (devman_usb_device_add(udev) != OK) {
		printf("xhci: port %d: devman does not take the device\n",
		    dev->port);
		devman_usb_device_delete(udev);
		return;
	}
	dev->devman = udev;
}

/*
 * Add the devices for drivers to devman, when devman is there.
 */
void
server_poll(void)
{
	endpoint_t ep;
	u32_t tree;
	int i;

	if (!devman_up) {
		/*
		 * devman answers DEVMAN_ADD_DEV with EAGAIN until its tree
		 * exists, and libdevman panics on an error. devman publishes
		 * DEVMAN_TREE_KEY when the tree exists.
		 */
		if (ds_retrieve_label_endpt("devman", &ep) != OK ||
		    ds_retrieve_u32(DEVMAN_TREE_KEY, &tree) != OK)
			return;
		devman_init();
		devman_usb_init(bind_cb, unbind_cb);
		devman_up = TRUE;
	}
	for (i = 0; i < MAX_DEVS; i++)
		if (devs[i].used && devs[i].ifaces != 0 &&
		    devs[i].devman == NULL && devs[i].driver == NONE)
			add_to_devman(&devs[i]);
}

/*
 * Tell if an interface for a driver is a mass storage interface.
 */
static int
is_mass_storage(const struct usbdev *dev)
{
	unsigned int off;
	const u8_t *d;

	for (off = 0; off + 2 <= dev->config_len && dev->config[off] >= 2;
	    off += dev->config[off]) {
		d = &dev->config[off];
		if (d[1] == UDESC_INTERFACE && d[0] >= 9 && d[3] == 0 &&
		    d[2] < 32 && (dev->ifaces & (1U << d[2])) &&
		    d[5] == UICLASS_MASS)
			return TRUE;
	}
	return FALSE;
}

static void
announce(struct usbdev *dev)
{
	message a;

	memset(&a, 0, sizeof(a));
	a.m_type = USB_ANNOUCE_DEV;
	a.USB_DEV_ID = dev - devs;
	a.USB_INTERFACES = dev->ifaces;
	(void)asynsend3(dev->driver, &a, AMF_NOREPLY);
}

/*
 * Give the boot driver the free mass storage device on the lowest port that
 * no boot driver had, if it has no device.
 */
static void
boot_bind(void)
{
	struct usbdev *dev = NULL;
	int i;

	if (boot_driver == NONE || devman_up || dev_of_driver(boot_driver))
		return;
	for (i = 0; i < MAX_DEVS; i++)
		if (devs[i].used && devs[i].ifaces != 0 &&
		    devs[i].driver == NONE && !devs[i].boot_tried &&
		    is_mass_storage(&devs[i]) &&
		    (dev == NULL || devs[i].port < dev->port))
			dev = &devs[i];
	if (dev == NULL)
		return;
	printf("xhci: port %d: the disk is for the boot\n", dev->port);
	dev->driver = boot_driver;
	dev->boot_tried = TRUE;
	announce(dev);
}

/*
 * A driver that devman did not bind sends USB_RQ_INIT before devman runs: a
 * new boot driver. The RAM disk stopped the boot driver before it.
 */
static int
boot_start(endpoint_t ep)
{
	int i;

	if (devman_up)
		return EPERM;
	for (i = 0; i < MAX_DEVS; i++)
		if (devs[i].used && devs[i].driver == boot_driver)
			devs[i].driver = NONE;
	boot_driver = ep;
	return OK;
}

void
server_attach(struct usbdev *dev)
{
	dev->driver = NONE;
	dev->devman = NULL;
	dev->boot_tried = FALSE;
	boot_bind();
	server_poll();
}

void
server_detach(struct usbdev *dev)
{
	message m;

	if (dev->driver != NONE) {
		memset(&m, 0, sizeof(m));
		m.m_type = USB_WITHDRAW_DEV;
		m.USB_DEV_ID = dev - devs;
		(void)asynsend3(dev->driver, &m, AMF_NOREPLY);
		dev->driver = NONE;
	}
	if (dev->devman != NULL) {
		devman_usb_device_remove(dev->devman);
		devman_usb_device_delete(dev->devman);
		dev->devman = NULL;
	}
	dev->ifaces = 0;
}

static void
reply(endpoint_t ep, int result, unsigned int urb_id)
{
	message m;

	memset(&m, 0, sizeof(m));
	m.m_type = USB_REPLY;
	m.USB_RESULT = result;
	m.USB_URB_ID = urb_id;
	if (ipc_send(ep, &m) != OK)
		printf("xhci: unable to reply to %d\n", ep);
}

static void
do_init(message *m)
{
	struct usbdev *dev = dev_of_driver(m->m_source);

	if (dev != NULL) {
		reply(m->m_source, OK, 0);
		announce(dev);
		return;
	}
	reply(m->m_source, boot_start(m->m_source), 0);
	boot_bind();
}

/*
 * Do the transfer of a URB. Give the result in its status: 0, or an error
 * number.
 */
static void
do_transfer(struct usbdev *dev, struct usb_urb *urb, size_t avail)
{
	struct usb_setup setup;
	size_t len = urb->size, actual = 0;
	int r, dci, in;

	if (len > avail) {
		urb->status = EINVAL;
		return;
	}
	switch (urb->type) {
	case USB_TRANSFER_CTL:
		memcpy(&setup, urb->setup_packet, sizeof(setup));
		in = (setup.bmRequestType & 0x80) != 0;
		if (setup.wLength > len || setup.wLength > PAGE) {
			r = EINVAL;
			break;
		}
		if (!in)
			memcpy(dev->buf, urb->buffer, setup.wLength);
		r = control_xfer(dev, &setup, &actual);
		if (r == OK && in)
			memcpy(urb->buffer, dev->buf, actual);
		if (r == OK && !in)
			actual = setup.wLength;
		break;
	case USB_TRANSFER_BLK:
		in = urb->direction == URB_DIR_IN;
		dci = (urb->endpoint & 0xf) * 2 + in;
		if (len > XFER_MAX || dev->xbuf == NULL) {
			r = EINVAL;
			break;
		}
		if (!in)
			memcpy(dev->xbuf, urb->buffer, len);
		r = bulk_xfer(dev, dci, len, &actual);
		if (r == OK && in)
			memcpy(urb->buffer, dev->xbuf, actual);
		break;
	default:
		r = EINVAL;		/* isochronous and interrupt */
	}
	urb->status = r;
	urb->actual_length = r == OK ? actual : 0;
}

static void
do_send_urb(message *m)
{
	struct usbdev *dev = dev_of_driver(m->m_source);
	cp_grant_id_t gid = m->USB_GRANT_ID;
	size_t gsize = m->USB_GRANT_SIZE;
	struct usb_urb *urb;
	unsigned int id;
	message c;

	/* The grant starts at dev_id: the first field (next) is private. */
	if (dev == NULL) {
		reply(m->m_source, EPERM, 0);
		return;
	}
	if (gsize < sizeof(*urb) - offsetof(struct usb_urb, dev_id) ||
	    gsize > sizeof(*urb) + XFER_MAX) {
		reply(m->m_source, EINVAL, 0);
		return;
	}
	if ((urb = malloc(gsize + offsetof(struct usb_urb, dev_id))) == NULL) {
		reply(m->m_source, ENOMEM, 0);
		return;
	}
	if (sys_safecopyfrom(m->m_source, gid, 0, (vir_bytes)&urb->dev_id,
	    gsize) != OK) {
		free(urb);
		reply(m->m_source, EINVAL, 0);
		return;
	}
	if (dev_of_id(urb->dev_id) != dev) {
		free(urb);
		reply(m->m_source, EINVAL, 0);
		return;
	}
	if ((id = next_urb_id++) == USB_INVALID_URB_ID)
		id = next_urb_id++;
	urb->urb_id = id;
	reply(m->m_source, OK, id);

	do_transfer(dev, urb, gsize + offsetof(struct usb_urb, dev_id) -
	    offsetof(struct usb_urb, buffer));

	if (sys_safecopyto(m->m_source, gid, 0, (vir_bytes)&urb->dev_id,
	    gsize) != OK)
		printf("xhci: unable to copy URB %u to %d\n", id,
		    m->m_source);
	free(urb);
	memset(&c, 0, sizeof(c));
	c.m_type = USB_COMPLETE_URB;
	c.USB_URB_ID = id;
	(void)asynsend3(m->m_source, &c, AMF_NOREPLY);
}

void
server_message(message *m)
{
	struct usbdev *dev;

	if (devman_up && devman_handle_msg(m))
		return;

	switch (m->m_type) {
	case USB_RQ_INIT:
		do_init(m);
		break;
	case USB_RQ_DEINIT:
		if ((dev = dev_of_driver(m->m_source)) != NULL)
			dev->driver = NONE;
		break;
	case USB_RQ_SEND_URB:
		do_send_urb(m);
		break;
	case USB_RQ_CANCEL_URB:
	case USB_RQ_SEND_INFO:
		/* A URB is complete when its reply is sent. */
		reply(m->m_source, dev_of_driver(m->m_source) != NULL ? OK :
		    EPERM, m->USB_URB_ID);
		break;
	default:
		break;
	}
}
