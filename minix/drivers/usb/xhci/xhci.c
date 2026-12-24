/*
 * xhci: a driver for USB 3 host controllers (xHCI).
 *
 * The driver takes the controller from the BIOS, resets it, and finds the
 * devices on the ports of the root hub. For each device it reads the device
 * and configuration descriptors and configures all the endpoints of
 * alternate setting 0.
 *
 * The driver itself serves the HID interfaces with an interrupt IN
 * endpoint. Keyboards use the boot protocol; pointers use the report
 * protocol (see hid.c). The driver sends the input events to the input
 * server through libinputdriver.
 *
 * For the other interfaces (for example USB mass storage), the driver adds
 * the device to devman, and devmand starts a driver for it. That driver
 * sends its transfers with the USB driver protocol of libusb (server.c).
 *
 * Commands, control transfers and bulk transfers are synchronous: the
 * driver polls the event ring until the completion event comes. Interrupt
 * transfers of HID interfaces are asynchronous: the interrupt handler takes
 * their events from the event ring and queues the next transfer. A timer
 * also polls the event ring, so that input works when the interrupt does
 * not come, and repeats keys.
 *
 * Limits: no external hubs, one configuration, alternate setting 0, one
 * interrupter, no MSI, no isochronous endpoints, and no interrupt
 * transfers for other drivers.
 */

#include <minix/drivers.h>
#include <minix/inputdriver.h>
#include <minix/vm.h>
#include <machine/pci.h>
#include <sys/mman.h>

#include "xhci.h"
#include "usbdev.h"
#include "hid.h"

#define MAX_SLOTS	32
#define MAX_HIDS	16
#define RING_TRBS	64		/* the last TRB is the link */
#define EVENT_TRBS	256
#define WAIT_MS		1000		/* time limit of a command */
#define XFER_MS		10000		/* time limit of a bulk transfer */
#define POLL_MS		100		/* poll interval of the event ring */

enum { HID_NONE, HID_KBD, HID_PTR };

struct hidif {
	int kind;
	struct usbdev *dev;
	int iface;
	int dci;		/* device context index of the endpoint */
	int mps;
	int interval;		/* bInterval */
	int rdesc_len;		/* length of the report descriptor */
	u8_t *buf;
	phys_bytes buf_phys;
	struct hid_kbd kbd;
	struct hid_ptr ptr;
};

static volatile u8_t *regs, *op, *rt;
static volatile u32_t *db;
static int nports, nslots, csz, irq, irq_hook, pci_devind;

static u64_t *dcbaa;
static phys_bytes dcbaa_phys;
static struct ring cmd_ring;
static volatile struct xhci_trb *events;
static phys_bytes events_phys;
static unsigned int ev_deq;
static u32_t ev_cycle;

static volatile int cmd_done, cmd_cc, cmd_slot;
static phys_bytes cmd_wait;

struct usbdev devs[MAX_DEVS];
static struct usbdev *slot_dev[MAX_SLOTS + 1];
static struct hidif hids[MAX_HIDS];
static u8_t port_pending[256];
static int in_service;
static unsigned int led_mask;

static void process_events(void);

static int exiting;		/* a SIGTERM came: stop when idle */

/*
 * Registers.
 */
static u32_t
op_read(unsigned int off)
{
	return *(volatile u32_t *)(op + off);
}

static void
op_write(unsigned int off, u32_t v)
{
	*(volatile u32_t *)(op + off) = v;
}

static void
op_write64(unsigned int off, u64_t v)
{
	op_write(off, (u32_t)v);
	op_write(off + 4, (u32_t)(v >> 32));
}

static void
rt_write(unsigned int off, u32_t v)
{
	*(volatile u32_t *)(rt + off) = v;
}

static void
rt_write64(unsigned int off, u64_t v)
{
	rt_write(off, (u32_t)v);
	rt_write(off + 4, (u32_t)(v >> 32));
}

static int
wait_op(unsigned int off, u32_t mask, u32_t value, unsigned int ms)
{
	while (ms-- > 0) {
		if ((op_read(off) & mask) == value)
			return OK;
		micro_delay(1000);
	}
	return ETIMEDOUT;
}

static void *
dma_alloc(size_t len, phys_bytes *phys)
{
	void *p;

	if ((p = alloc_contig(len, AC_ALIGN4K, phys)) == NULL)
		panic("xhci: out of DMA memory");
	memset(p, 0, len);
	return p;
}

static clock_t
ms_ticks(unsigned int ms)
{
	return (clock_t)((ms * sys_hz() + 999) / 1000);
}

/*
 * Rings. The producer writes the cycle bit last, so that the controller
 * sees a TRB only when the TRB is complete.
 */
static void
ring_init(struct ring *r)
{
	volatile struct xhci_trb *link;

	if (r->trb == NULL)
		r->trb = dma_alloc(RING_TRBS * sizeof(*r->trb), &r->phys);
	else
		memset((void *)r->trb, 0, RING_TRBS * sizeof(*r->trb));
	link = &r->trb[RING_TRBS - 1];
	link->param = r->phys;
	link->control = TRB_TYPE(TRB_LINK) | TRB_TC;
	r->enq = 0;
	r->cycle = 1;
}

static phys_bytes
ring_push(struct ring *r, u64_t param, u32_t status, u32_t control)
{
	volatile struct xhci_trb *t = &r->trb[r->enq];
	phys_bytes phys = r->phys + r->enq * sizeof(*t);

	t->param = param;
	t->status = status;
	__sync_synchronize();
	t->control = control | r->cycle;
	if (++r->enq == RING_TRBS - 1) {
		volatile struct xhci_trb *link = &r->trb[RING_TRBS - 1];

		__sync_synchronize();
		link->control = (link->control & ~TRB_CYCLE) | r->cycle;
		r->cycle ^= 1;
		r->enq = 0;
	}
	return phys;
}

static void
ring_doorbell(int slot, int target)
{
	__sync_synchronize();
	db[slot] = target;
}

/*
 * Wait until *flag is set, at most ms milliseconds, and take the events
 * from the event ring.
 */
static int
wait_flag(volatile int *flag, unsigned int ms)
{
	unsigned int us;

	for (us = 0; us < ms * 1000; us += 50) {
		process_events();
		if (*flag)
			return OK;
		micro_delay(50);
	}
	return ETIMEDOUT;
}

static int
command(u64_t param, u32_t control, int *slot)
{
	cmd_done = FALSE;
	cmd_wait = ring_push(&cmd_ring, param, 0, control);
	ring_doorbell(0, 0);
	if (wait_flag(&cmd_done, WAIT_MS) != OK) {
		printf("xhci: command %u: no completion\n",
		    TRB_GET_TYPE(control));
		return ETIMEDOUT;
	}
	if (slot != NULL)
		*slot = cmd_slot;
	if (cmd_cc != CC_SUCCESS) {
		printf("xhci: command %u: completion code %d\n",
		    TRB_GET_TYPE(control), cmd_cc);
		return EIO;
	}
	return OK;
}

/*
 * After an error or a time-out, make the endpoint usable again: reset a
 * halted endpoint or stop a running endpoint, and move its dequeue pointer
 * after the TRBs that are in the ring.
 */
static void
ep_restart(struct usbdev *dev, int dci, int halted)
{
	struct ring *r = &dev->ep[dci].ring;
	u32_t target = TRB_SLOT(dev->slot) | TRB_EP(dci);

	(void)command(0, TRB_TYPE(halted ? TRB_RESET_EP : TRB_STOP_EP) |
	    target, NULL);
	(void)command((r->phys + r->enq * sizeof(*r->trb)) | r->cycle,
	    TRB_TYPE(TRB_SET_TR_DEQ) | target, NULL);
}

/*
 * Wait for the end of the transfer on an endpoint. Give the number of
 * bytes that were not transferred in *residue.
 */
static int
ep_wait(struct usbdev *dev, int dci, unsigned int ms, unsigned int *residue)
{
	struct endpoint *e = &dev->ep[dci];

	if (wait_flag(&e->done, ms) != OK) {
		printf("xhci: port %d endpoint %d: no completion\n",
		    dev->port, dci);
		ep_restart(dev, dci, FALSE);
		return ETIMEDOUT;
	}
	*residue = e->residue;
	switch (e->cc) {
	case CC_SUCCESS:
	case CC_SHORT_PACKET:
		return OK;
	case CC_STALL:
		ep_restart(dev, dci, TRUE);
		return EPIPE;
	default:
		printf("xhci: port %d endpoint %d: completion code %d\n",
		    dev->port, dci, e->cc);
		ep_restart(dev, dci, TRUE);
		return EIO;
	}
}

/*
 * The event of a transfer on an endpoint that the driver does not serve
 * itself. A short packet in the data stage of a control transfer gives the
 * residue; the status stage then ends the transfer.
 */
static void
ep_event(struct endpoint *e, u64_t param, int cc, unsigned int len)
{
	if (e->data != 0 && param == e->data) {
		if (cc == CC_SHORT_PACKET)
			e->residue = len;
		if (cc == CC_SUCCESS || cc == CC_SHORT_PACKET)
			return;
	} else if (param != e->wait && cc == CC_SUCCESS)
		return;
	if (e->data == 0)
		e->residue = len;
	e->cc = cc;
	e->done = TRUE;
}

/*
 * A control transfer on endpoint 0, with the data in dev->buf. Give the
 * length of the data stage in *actual, if actual is not NULL.
 */
int
control_xfer(struct usbdev *dev, const struct usb_setup *setup,
	size_t *actual)
{
	struct endpoint *e = &dev->ep[1];
	u64_t param;
	unsigned int len = setup->wLength, residue;
	int r, in = (setup->bmRequestType & 0x80) != 0;
	u32_t trt = len == 0 ? 0 : in ? TRB_TRT_IN : TRB_TRT_OUT;

	if (len > PAGE)
		return EINVAL;
	memcpy(&param, setup, sizeof(param));
	if (in)
		memset(dev->buf, 0, PAGE);
	e->done = FALSE;
	e->residue = 0;
	e->data = 0;
	ring_push(&e->ring, param, 8, TRB_TYPE(TRB_SETUP) | TRB_IDT | trt);
	if (len > 0)
		e->data = ring_push(&e->ring, dev->buf_phys, len,
		    TRB_TYPE(TRB_DATA) | TRB_ISP | (in ? TRB_DIR_IN : 0));
	e->wait = ring_push(&e->ring, 0, 0, TRB_TYPE(TRB_STATUS) |
	    TRB_IOC | (len > 0 && in ? 0 : TRB_DIR_IN));
	ring_doorbell(dev->slot, 1);
	if ((r = ep_wait(dev, 1, WAIT_MS, &residue)) != OK)
		return r;
	if (actual != NULL)
		*actual = residue < len ? len - residue : 0;
	return OK;
}

static int
control(struct usbdev *dev, u8_t type, u8_t req, u16_t value, u16_t index,
	u16_t len)
{
	struct usb_setup setup;

	setup.bmRequestType = type;
	setup.bRequest = req;
	setup.wValue = value;
	setup.wIndex = index;
	setup.wLength = len;
	return control_xfer(dev, &setup, NULL);
}

/*
 * A bulk transfer on the endpoint with the index dci, with the data in
 * dev->xbuf. The buffer is aligned to 64 KB, thus one TRB is sufficient.
 */
int
bulk_xfer(struct usbdev *dev, int dci, size_t len, size_t *actual)
{
	struct endpoint *e = &dev->ep[dci];
	unsigned int residue;
	int r;

	if (dci < 2 || dci >= MAX_EPS || (e->type != EP_TYPE_BULK_IN &&
	    e->type != EP_TYPE_BULK_OUT) || len > XFER_MAX)
		return EINVAL;
	e->done = FALSE;
	e->residue = 0;
	e->data = 0;
	e->wait = ring_push(&e->ring, dev->xbuf_phys, len,
	    TRB_TYPE(TRB_NORMAL) | TRB_IOC | TRB_ISP);
	ring_doorbell(dev->slot, dci);
	if ((r = ep_wait(dev, dci, XFER_MS, &residue)) != OK)
		return r;
	*actual = residue < len ? len - residue : 0;
	return OK;
}

/*
 * The contexts: number 0 of the input context is the input control
 * context, number 1 the slot context, and number 1 + DCI an endpoint.
 */
static u32_t *
in_ctx(struct usbdev *dev, int n)
{
	return (u32_t *)(dev->in_ctx + n * csz);
}

/*
 * Interrupt transfers of HID interfaces.
 */
static void
hid_queue(struct hidif *h)
{
	ring_push(&h->dev->ep[h->dci].ring, h->buf_phys, h->mps,
	    TRB_TYPE(TRB_NORMAL) | TRB_IOC | TRB_ISP);
	ring_doorbell(h->dev->slot, h->dci);
}

static void
hid_complete(struct hidif *h, int cc, unsigned int residue)
{
	size_t len;

	if (cc != CC_SUCCESS && cc != CC_SHORT_PACKET) {
		printf("xhci: port %d interface %d: completion code %d, "
		    "interface stopped\n", h->dev->port, h->iface, cc);
		h->kind = HID_NONE;
		return;
	}
	len = residue < (unsigned int)h->mps ? h->mps - residue : 0;
	if (h->kind == HID_KBD)
		hid_kbd_report(&h->kbd, h->buf, len, getticks());
	else
		hid_ptr_report(&h->ptr, h->buf, len);
	hid_queue(h);
}

/*
 * Take all events from the event ring.
 */
static void
process_events(void)
{
	volatile struct xhci_trb *ev;
	int moved = FALSE, i, dci;

	while (((ev = &events[ev_deq])->control & TRB_CYCLE) == ev_cycle) {
		u64_t param = ev->param;
		u32_t status = ev->status, ctl = ev->control;
		int slot = TRB_GET_SLOT(ctl), cc = TRB_GET_CC(status);

		switch (TRB_GET_TYPE(ctl)) {
		case TRB_EV_COMMAND:
			if (param == cmd_wait) {
				cmd_cc = cc;
				cmd_slot = slot;
				cmd_done = TRUE;
			}
			break;
		case TRB_EV_TRANSFER:
			if (slot < 1 || slot > MAX_SLOTS ||
			    slot_dev[slot] == NULL)
				break;
			dci = TRB_GET_EP(ctl);
			for (i = 0; i < MAX_HIDS; i++)
				if (hids[i].kind != HID_NONE &&
				    hids[i].dev == slot_dev[slot] &&
				    hids[i].dci == dci)
					break;
			if (i < MAX_HIDS)
				hid_complete(&hids[i], cc,
				    TRB_GET_LEN(status));
			else
				ep_event(&slot_dev[slot]->ep[dci], param, cc,
				    TRB_GET_LEN(status));
			break;
		case TRB_EV_PORT:
			port_pending[(param >> 24) & 0xff] = TRUE;
			break;
		}

		moved = TRUE;
		if (++ev_deq == EVENT_TRBS) {
			ev_deq = 0;
			ev_cycle ^= 1;
		}
	}
	if (moved)
		rt_write64(XHCI_ERDP, (events_phys + ev_deq * sizeof(*ev)) |
		    XHCI_ERDP_EHB);
}

/*
 * The xHCI interval of an interrupt endpoint: 125 us * 2^interval.
 */
static int
ep_interval(int speed, int binterval)
{
	int i;

	if (speed == USB_SPEED_HIGH || speed == USB_SPEED_SUPER) {
		i = binterval - 1;
		return i < 0 ? 0 : i > 15 ? 15 : i;
	}
	/* Full and low speed: bInterval is in frames of 1 ms. */
	if (binterval < 1)
		binterval = 1;
	for (i = 0; (1 << (i + 1)) <= binterval * 8; i++)
		;
	return i < 3 ? 3 : i > 10 ? 10 : i;
}

static struct hidif *
hid_alloc(void)
{
	int i;

	for (i = 0; i < MAX_HIDS; i++)
		if (hids[i].kind == HID_NONE && hids[i].dev == NULL)
			return &hids[i];
	return NULL;
}

/*
 * Read the configuration descriptor and keep a copy of it. Record the
 * endpoints of alternate setting 0 of each interface. Add the HID
 * interfaces that have an interrupt IN endpoint, and record the other
 * interfaces for a driver.
 */
static int
parse_config(struct usbdev *dev)
{
	struct hidif *h = NULL;
	struct endpoint *e;
	unsigned int total, off;
	int cls = 0, sub = 0, proto = 0, iface = 0, alt = 0, n = 0, dci, in;
	unsigned int rdesc_len = 0;
	u8_t *d;

	if (control(dev, 0x80, UR_GET_DESCRIPTOR, UDESC_CONFIG << 8, 0, 9) !=
	    OK)
		return EIO;
	total = dev->buf[2] | (dev->buf[3] << 8);
	if (total > PAGE)
		total = PAGE;
	if (control(dev, 0x80, UR_GET_DESCRIPTOR, UDESC_CONFIG << 8, 0,
	    total) != OK)
		return EIO;
	free(dev->config);
	if ((dev->config = malloc(total)) == NULL)
		return ENOMEM;
	memcpy(dev->config, dev->buf, total);
	dev->config_len = total;
	dev->config_value = dev->buf[5];
	dev->ifaces = 0;

	for (off = 0; off + 2 <= total && dev->config[off] >= 2;
	    off += dev->config[off]) {
		d = &dev->config[off];
		if (d[1] == UDESC_INTERFACE && d[0] >= 9) {
			iface = d[2];
			alt = d[3];
			cls = d[5];
			sub = d[6];
			proto = d[7];
			rdesc_len = 0;
			h = NULL;
			if (alt == 0 && cls != UICLASS_HID && iface < 32) {
				dev->ifaces |= 1U << iface;
				n++;
			}
		} else if (d[1] == UDESC_HID && d[0] >= 9) {
			rdesc_len = d[7] | (d[8] << 8);
		} else if (d[1] == UDESC_ENDPOINT && d[0] >= 7 && alt == 0) {
			in = (d[2] & 0x80) != 0;
			dci = (d[2] & 0xf) * 2 + in;
			if (dci < 2)
				continue;
			e = &dev->ep[dci];
			switch (d[3] & 3) {
			case 2:
				e->type = in ? EP_TYPE_BULK_IN :
				    EP_TYPE_BULK_OUT;
				break;
			case 3:
				e->type = in ? EP_TYPE_INT_IN :
				    EP_TYPE_INT_OUT;
				break;
			default:
				continue;	/* isochronous */
			}
			e->mps = (d[4] | (d[5] << 8)) & 0x7ff;
			if (e->mps == 0 || e->mps > PAGE)
				e->mps = 8;
			e->interval = d[6];

			if (cls != UICLASS_HID || h != NULL ||
			    e->type != EP_TYPE_INT_IN)
				continue;
			if ((h = hid_alloc()) == NULL)
				continue;
			memset(&h->kbd, 0, sizeof(h->kbd));
			h->dev = dev;
			h->iface = iface;
			h->dci = dci;
			h->mps = e->mps;
			h->interval = e->interval;
			h->rdesc_len = rdesc_len;
			h->kind = (sub == UISUBCLASS_BOOT &&
			    proto == UIPROTO_KEYBOARD) ? HID_KBD : HID_PTR;
			n++;
		}
	}
	return n > 0 ? OK : ENODEV;
}

/*
 * Configure the endpoints of a device, other than endpoint 0.
 */
static int
configure_endpoints(struct usbdev *dev)
{
	struct endpoint *e;
	u32_t add = 1, *ctx;
	int dci, max_dci = 1, periodic;

	memset(dev->in_ctx, 0, PAGE);
	for (dci = 2; dci < MAX_EPS; dci++) {
		e = &dev->ep[dci];
		if (e->type == 0)
			continue;
		periodic = e->type == EP_TYPE_INT_IN ||
		    e->type == EP_TYPE_INT_OUT;
		ring_init(&e->ring);
		ctx = in_ctx(dev, 1 + dci);
		ctx[0] = periodic ?
		    EP_INTERVAL(ep_interval(dev->speed, e->interval)) : 0;
		ctx[1] = EP_CERR(3) | EP_TYPE(e->type) | EP_MPS(e->mps);
		ctx[2] = (u32_t)e->ring.phys | 1;
		ctx[3] = (u32_t)((u64_t)e->ring.phys >> 32);
		/* The average TRB length, and the payload of an interval. */
		ctx[4] = periodic ? e->mps | ((u32_t)e->mps << 16) : 3072;
		add |= 1U << dci;
		if (dci > max_dci)
			max_dci = dci;
	}
	in_ctx(dev, 0)[1] = add;
	ctx = in_ctx(dev, 1);
	ctx[0] = SLOT_ENTRIES(max_dci) | SLOT_SPEED(dev->speed);
	ctx[1] = SLOT_ROOT_PORT(dev->port);
	return command(dev->in_phys, TRB_TYPE(TRB_CONFIGURE_EP) |
	    TRB_SLOT(dev->slot), NULL);
}

static void
hid_start(struct hidif *h)
{
	struct usbdev *dev = h->dev;
	unsigned int len;
	int i;

	if (h->buf == NULL)
		h->buf = dma_alloc(PAGE, &h->buf_phys);
	if (h->kind == HID_KBD) {
		/* The boot protocol, and a report only on a change. */
		if (control(dev, 0x21, UR_HID_SET_PROTOCOL, 0, h->iface, 0) !=
		    OK)
			printf("xhci: port %d: SET_PROTOCOL failed\n",
			    dev->port);
		(void)control(dev, 0x21, UR_HID_SET_IDLE, 0, h->iface, 0);
		printf("xhci: port %d interface %d: keyboard\n", dev->port,
		    h->iface);
	} else {
		/* The report descriptor gives the fields of the reports. */
		len = h->rdesc_len;
		if (len == 0 || len > PAGE)
			len = PAGE;
		if (control(dev, 0x81, UR_GET_DESCRIPTOR,
		    UDESC_HID_REPORT << 8, h->iface, len) != OK ||
		    hid_ptr_parse(&h->ptr, dev->buf, len) != OK) {
			printf("xhci: port %d interface %d: not a pointer\n",
			    dev->port, h->iface);
			h->kind = HID_NONE;
			return;
		}
		for (i = 0; i < h->ptr.nfields; i++)
			if (h->ptr.field[i].page == INPUT_PAGE_GD)
				break;
		printf("xhci: port %d interface %d: %s pointer\n", dev->port,
		    h->iface, h->ptr.field[i].rel ? "relative" : "absolute");
	}
	hid_queue(h);
}

static void
set_leds(struct hidif *h)
{
	u8_t report = 0;

	if (led_mask & (1 << INPUT_LED_NUMLOCK)) report |= 0x01;
	if (led_mask & (1 << INPUT_LED_CAPSLOCK)) report |= 0x02;
	if (led_mask & (1 << INPUT_LED_SCROLLLOCK)) report |= 0x04;
	h->dev->buf[0] = report;
	(void)control(h->dev, 0x21, UR_HID_SET_REPORT, 0x0200, h->iface, 1);
}

/*
 * Give an address to the device on a port, and start its HID interfaces.
 */
static void
attach(int port, int speed)
{
	struct usb_device_desc *dd;
	struct usbdev *dev = NULL;
	u32_t *ctx;
	int i, slot, mps;

	for (i = 0; i < MAX_DEVS; i++)
		if (!devs[i].used) {
			dev = &devs[i];
			break;
		}
	if (dev == NULL)
		return;

	if (command(0, TRB_TYPE(TRB_ENABLE_SLOT), &slot) != OK)
		return;
	if (slot < 1 || slot > MAX_SLOTS) {
		(void)command(0, TRB_TYPE(TRB_DISABLE_SLOT) | TRB_SLOT(slot),
		    NULL);
		return;
	}
	if (dev->in_ctx == NULL) {
		dev->in_ctx = dma_alloc(PAGE, &dev->in_phys);
		dev->out_ctx = dma_alloc(PAGE, &dev->out_phys);
		dev->buf = dma_alloc(PAGE, &dev->buf_phys);
	}
	memset(dev->in_ctx, 0, PAGE);
	memset(dev->out_ctx, 0, PAGE);
	for (i = 0; i < MAX_EPS; i++)
		dev->ep[i].type = 0;
	dev->ep[1].type = EP_TYPE_CONTROL;
	ring_init(&dev->ep[1].ring);
	dev->ifaces = 0;
	dev->driver = NONE;
	dev->used = TRUE;
	dev->slot = slot;
	dev->port = port;
	dev->speed = speed;
	slot_dev[slot] = dev;
	dcbaa[slot] = dev->out_phys;

	switch (speed) {
	case USB_SPEED_LOW:
	case USB_SPEED_FULL:	mps = 8; break;
	case USB_SPEED_HIGH:	mps = 64; break;
	default:		mps = 512; break;
	}

	in_ctx(dev, 0)[1] = 0x3;		/* slot and endpoint 0 */
	ctx = in_ctx(dev, 1);
	ctx[0] = SLOT_ENTRIES(1) | SLOT_SPEED(speed);
	ctx[1] = SLOT_ROOT_PORT(port);
	ctx = in_ctx(dev, 2);
	ctx[1] = EP_CERR(3) | EP_TYPE(EP_TYPE_CONTROL) | EP_MPS(mps);
	ctx[2] = (u32_t)dev->ep[1].ring.phys | 1;
	ctx[3] = (u32_t)((u64_t)dev->ep[1].ring.phys >> 32);
	ctx[4] = 8;
	if (command(dev->in_phys, TRB_TYPE(TRB_ADDRESS_DEVICE) |
	    TRB_SLOT(slot), NULL) != OK)
		goto fail;

	/* The first 8 bytes give the maximum packet size of endpoint 0. */
	if (control(dev, 0x80, UR_GET_DESCRIPTOR, UDESC_DEVICE << 8, 0, 8) !=
	    OK)
		goto fail;
	dd = (struct usb_device_desc *)dev->buf;
	i = speed == USB_SPEED_SUPER ? 1 << dd->bMaxPacketSize0 :
	    dd->bMaxPacketSize0;
	if (i != mps && i >= 8) {
		in_ctx(dev, 0)[0] = 0;
		in_ctx(dev, 0)[1] = 0x2;	/* endpoint 0 */
		in_ctx(dev, 2)[1] = EP_CERR(3) | EP_TYPE(EP_TYPE_CONTROL) |
		    EP_MPS(i);
		if (command(dev->in_phys, TRB_TYPE(TRB_EVALUATE_CONTEXT) |
		    TRB_SLOT(slot), NULL) != OK)
			goto fail;
	}
	if (control(dev, 0x80, UR_GET_DESCRIPTOR, UDESC_DEVICE << 8, 0,
	    sizeof(*dd)) != OK)
		goto fail;
	printf("xhci: port %d: device %04x:%04x, class %d, speed %d\n", port,
	    dd->idVendor, dd->idProduct, dd->bDeviceClass, speed);
	if (dd->bDeviceClass == 9) {
		printf("xhci: port %d: hubs are not supported\n", port);
		return;
	}

	memcpy(&dev->desc, dd, sizeof(dev->desc));
	if (parse_config(dev) != OK)
		return;			/* no interface to serve */
	if (dev->ifaces != 0 && dev->xbuf == NULL &&
	    (dev->xbuf = alloc_contig(XFER_MAX, AC_ALIGN64K,
	    &dev->xbuf_phys)) == NULL) {
		printf("xhci: port %d: out of DMA memory\n", port);
		dev->ifaces = 0;
	}
	if (control(dev, 0x00, UR_SET_CONFIG, dev->config_value, 0, 0) !=
	    OK || configure_endpoints(dev) != OK)
		goto fail;
	for (i = 0; i < MAX_HIDS; i++)
		if (hids[i].dev == dev && hids[i].kind != HID_NONE) {
			hid_start(&hids[i]);
			if (hids[i].kind == HID_KBD)
				set_leds(&hids[i]);
		}
	if (dev->ifaces != 0)
		server_attach(dev);
	return;

fail:
	printf("xhci: port %d: the device does not answer\n", port);
}

static void
detach(struct usbdev *dev)
{
	int i;

	for (i = 0; i < MAX_HIDS; i++)
		if (hids[i].dev == dev) {
			if (hids[i].kind == HID_KBD)
				hid_kbd_release_all(&hids[i].kbd);
			hids[i].kind = HID_NONE;
			hids[i].dev = NULL;
		}
	server_detach(dev);
	(void)command(0, TRB_TYPE(TRB_DISABLE_SLOT) | TRB_SLOT(dev->slot),
	    NULL);
	dcbaa[dev->slot] = 0;
	slot_dev[dev->slot] = NULL;
	dev->used = FALSE;
	printf("xhci: port %d: device removed\n", dev->port);
}

static struct usbdev *
port_dev(int port)
{
	int i;

	for (i = 0; i < MAX_DEVS; i++)
		if (devs[i].used && devs[i].port == port)
			return &devs[i];
	return NULL;
}

/*
 * Examine a port after a change: reset a new device, and attach it.
 */
static void
port_check(int port)
{
	struct usbdev *dev = port_dev(port);
	u32_t sc;
	int ms;

	sc = op_read(XHCI_PORTSC(port));
	op_write(XHCI_PORTSC(port), (sc & XHCI_PS_KEEP) |
	    (sc & XHCI_PS_CHANGES));

	if (dev != NULL && (!(sc & XHCI_PS_CCS) || (sc & XHCI_PS_CSC))) {
		detach(dev);
		dev = NULL;
	}
	if (!(sc & XHCI_PS_CCS) || dev != NULL)
		return;

	if (!(sc & XHCI_PS_PED)) {
		/* USB 2 ports need a reset; USB 3 ports enable themselves. */
		op_write(XHCI_PORTSC(port), (sc & XHCI_PS_KEEP) | XHCI_PS_PR);
		for (ms = 0; ms < 500; ms++) {
			micro_delay(1000);
			sc = op_read(XHCI_PORTSC(port));
			if (sc & XHCI_PS_PRC)
				break;
		}
		op_write(XHCI_PORTSC(port), (sc & XHCI_PS_KEEP) |
		    (sc & XHCI_PS_CHANGES));
		if (!(sc & XHCI_PS_PED))
			return;
		micro_delay(10000);	/* reset recovery */
	}
	attach(port, XHCI_PS_SPEED(sc));
}

static void
service_ports(void)
{
	int port;

	if (in_service)
		return;
	in_service = TRUE;
	for (port = 1; port <= nports; port++)
		if (port_pending[port]) {
			port_pending[port] = FALSE;
			port_check(port);
		}
	in_service = FALSE;
}

/*
 * The timer: the next poll of the event ring, or the next key repeat.
 */
static void
set_alarm(void)
{
	clock_t now = getticks(), next = now + ms_ticks(POLL_MS);
	int i, r;

	for (i = 0; i < MAX_HIDS; i++)
		if (hids[i].kind == HID_KBD && hids[i].kbd.repeat_key != 0 &&
		    hids[i].kbd.repeat_at < next)
			next = hids[i].kbd.repeat_at;
	if (next <= now)
		next = now + 1;
	if ((r = sys_setalarm(next, 1 /*absolute*/)) != OK)
		panic("xhci: sys_setalarm failed: %d", r);
}

static void
xhci_alarm(clock_t stamp)
{
	int i;

	process_events();
	service_ports();
	server_poll();
	for (i = 0; i < MAX_HIDS; i++)
		if (hids[i].kind == HID_KBD)
			hid_kbd_repeat(&hids[i].kbd, stamp);
	set_alarm();
}

static void
xhci_intr(unsigned int UNUSED(mask))
{
	u32_t sts = op_read(XHCI_USBSTS);

	if (sts & XHCI_STS_HSE)
		printf("xhci: host system error\n");
	op_write(XHCI_USBSTS, sts & (XHCI_STS_EINT | XHCI_STS_PCD));
	rt_write(XHCI_IMAN, XHCI_IMAN_IE | XHCI_IMAN_IP);
	process_events();
	service_ports();
	set_alarm();
	sys_irqenable(&irq_hook);
}

static void
xhci_leds(unsigned int mask)
{
	int i;

	led_mask = mask;
	for (i = 0; i < MAX_HIDS; i++)
		if (hids[i].kind == HID_KBD)
			set_leds(&hids[i]);
}

static void xhci_exit_if_idle(void);

static void
xhci_other(message *m, int ipc_status)
{
	if (is_ipc_notify(ipc_status))
		return;
	server_message(m);
	process_events();
	service_ports();
	xhci_exit_if_idle();
}

static struct inputdriver xhci_tab = {
	.idr_leds	= xhci_leds,
	.idr_intr	= xhci_intr,
	.idr_alarm	= xhci_alarm,
	.idr_other	= xhci_other,
};

/*
 * Take the controller from the BIOS (USB legacy support capability).
 */
static void
bios_handoff(u32_t hccparams)
{
	unsigned int off = XHCI_HCC_XECP(hccparams) * 4;
	volatile u32_t *cap;
	u32_t v;
	int ms;

	while (off != 0) {
		cap = (volatile u32_t *)(regs + off);
		v = cap[0];
		if (XHCI_XCAP_ID(v) == XHCI_XCAP_LEGACY) {
			if (v & XHCI_LEGACY_BIOS_OWNED) {
				cap[0] = v | XHCI_LEGACY_OS_OWNED;
				for (ms = 0; ms < 1000; ms++) {
					if (!(cap[0] & XHCI_LEGACY_BIOS_OWNED))
						break;
					micro_delay(1000);
				}
				if (cap[0] & XHCI_LEGACY_BIOS_OWNED) {
					printf("xhci: the BIOS keeps the "
					    "controller\n");
					cap[0] &= ~XHCI_LEGACY_BIOS_OWNED;
				}
			}
			/* Disable the SMIs, and clear the SMI events. */
			cap[1] = (cap[1] & ((7 << 1) | (0xff << 5) |
			    (7 << 17))) | (7U << 29);
			return;
		}
		if (XHCI_XCAP_NEXT(v) == 0)
			return;
		off += XHCI_XCAP_NEXT(v) * 4;
	}
}

/*
 * On Intel 7, 8 and 9 series chipsets, the ports go to the EHCI controller
 * until the xHCI driver takes them (XUSB2PR and USB3_PSSEN).
 */
static void
intel_route_ports(u16_t vid, u16_t did)
{
	if (vid != 0x8086 || (did != 0x1e31 && did != 0x8c31 &&
	    did != 0x9c31 && did != 0x8cb1 && did != 0x9cb1))
		return;
	pci_attr_w32(pci_devind, 0xd8, pci_attr_r32(pci_devind, 0xdc));
	pci_attr_w32(pci_devind, 0xd0, pci_attr_r32(pci_devind, 0xd4));
}

static void
xhci_probe(void)
{
	phys_bytes base, size;
	int r, ioflag;
	u16_t vid, did;

	pci_init();
	if ((r = pci_first_dev(&pci_devind, &vid, &did)) <= 0)
		panic("xhci: no controller found");
	pci_reserve(pci_devind);
	if ((r = pci_get_bar(pci_devind, PCI_BAR, &base, &size, &ioflag)) !=
	    OK || ioflag)
		panic("xhci: BAR 0 is not a register area: %d", r);
	pci_attr_w16(pci_devind, PCI_CR, pci_attr_r16(pci_devind, PCI_CR) |
	    PCI_CR_MEM_EN | PCI_CR_MAST_EN);
	regs = (volatile u8_t *)vm_map_phys(SELF, (void *)base, size);
	if (regs == MAP_FAILED)
		panic("xhci: unable to map the registers");
	irq = pci_attr_r8(pci_devind, PCI_ILR);
	intel_route_ports(vid, did);
	printf("xhci: controller %04x:%04x, IRQ %d\n", vid, did, irq);
}

static void
xhci_init(void)
{
	volatile struct xhci_erst *erst;
	phys_bytes erst_phys, sp_phys, page_phys;
	u32_t hcs1, hcs2, hcc;
	u64_t *sp;
	int i, nsp, r;

	hcs1 = *(volatile u32_t *)(regs + XHCI_HCSPARAMS1);
	hcs2 = *(volatile u32_t *)(regs + XHCI_HCSPARAMS2);
	hcc = *(volatile u32_t *)(regs + XHCI_HCCPARAMS1);
	op = regs + *(volatile u8_t *)(regs + XHCI_CAPLENGTH);
	rt = regs + (*(volatile u32_t *)(regs + XHCI_RTSOFF) & ~0x1f);
	db = (volatile u32_t *)(regs +
	    (*(volatile u32_t *)(regs + XHCI_DBOFF) & ~0x3));
	nports = XHCI_HCS1_PORTS(hcs1);
	nslots = XHCI_HCS1_SLOTS(hcs1);
	if (nslots > MAX_SLOTS)
		nslots = MAX_SLOTS;
	csz = (hcc & XHCI_HCC_CSZ) ? 64 : 32;

	bios_handoff(hcc);

	/* Stop and reset the controller. */
	if (wait_op(XHCI_USBSTS, XHCI_STS_CNR, 0, 1000) != OK)
		panic("xhci: the controller is not ready");
	op_write(XHCI_USBCMD, op_read(XHCI_USBCMD) & ~XHCI_CMD_RS);
	if (wait_op(XHCI_USBSTS, XHCI_STS_HCH, XHCI_STS_HCH, 100) != OK)
		panic("xhci: the controller does not stop");
	op_write(XHCI_USBCMD, XHCI_CMD_HCRST);
	if (wait_op(XHCI_USBCMD, XHCI_CMD_HCRST, 0, 1000) != OK ||
	    wait_op(XHCI_USBSTS, XHCI_STS_CNR, 0, 1000) != OK)
		panic("xhci: the reset does not end");

	op_write(XHCI_CONFIG, nslots);

	/* Device context base address array, with the scratchpad. */
	dcbaa = dma_alloc(PAGE, &dcbaa_phys);
	if ((nsp = XHCI_HCS2_SPB(hcs2)) > 0) {
		if (nsp > PAGE / 8)
			panic("xhci: %d scratchpad pages", nsp);
		sp = dma_alloc(PAGE, &sp_phys);
		for (i = 0; i < nsp; i++) {
			(void)dma_alloc(PAGE, &page_phys);
			sp[i] = page_phys;
		}
		dcbaa[0] = sp_phys;
	}
	op_write64(XHCI_DCBAAP, dcbaa_phys);

	ring_init(&cmd_ring);
	op_write64(XHCI_CRCR, cmd_ring.phys | XHCI_CRCR_RCS);

	/* One event ring segment for interrupter 0. */
	events = dma_alloc(EVENT_TRBS * sizeof(*events), &events_phys);
	erst = dma_alloc(sizeof(*erst), &erst_phys);
	erst->base = events_phys;
	erst->size = EVENT_TRBS;
	ev_deq = 0;
	ev_cycle = 1;
	rt_write(XHCI_ERSTSZ, 1);
	rt_write64(XHCI_ERDP, events_phys);
	rt_write64(XHCI_ERSTBA, erst_phys);
	rt_write(XHCI_IMOD, 4000);		/* 1 ms */
	rt_write(XHCI_IMAN, XHCI_IMAN_IE | XHCI_IMAN_IP);

	if ((r = sys_irqsetpolicy(irq, 0, &irq_hook)) != OK)
		panic("xhci: sys_irqsetpolicy failed: %d", r);
	if ((r = sys_irqenable(&irq_hook)) != OK)
		panic("xhci: sys_irqenable failed: %d", r);

	op_write(XHCI_USBCMD, XHCI_CMD_RS | XHCI_CMD_INTE);
	if (wait_op(XHCI_USBSTS, XHCI_STS_HCH, 0, 100) != OK)
		panic("xhci: the controller does not start");

	printf("xhci: %d ports, %d slots, %d-byte contexts\n", nports, nslots,
	    csz);

	/* Power the ports, and examine each port once. */
	for (i = 1; i <= nports; i++) {
		u32_t sc = op_read(XHCI_PORTSC(i));

		if (!(sc & XHCI_PS_PP))
			op_write(XHCI_PORTSC(i), (sc & XHCI_PS_KEEP) |
			    XHCI_PS_PP);
		port_pending[i] = TRUE;
	}
	micro_delay(20000);
}

/*
 * Stop the controller: no more DMA, and no interrupt. The interrupt line
 * can be shared with other devices, and a pending interrupt of a stopped
 * driver keeps the line asserted.
 */
static void
xhci_stop(void)
{
	op_write(XHCI_USBCMD, 0);
	(void)wait_op(XHCI_USBSTS, XHCI_STS_HCH, XHCI_STS_HCH, 100);
	rt_write(XHCI_IMAN, XHCI_IMAN_IP);
	op_write(XHCI_USBSTS, XHCI_STS_EINT | XHCI_STS_PCD);
	op_write(XHCI_USBCMD, XHCI_CMD_HCRST);
	(void)wait_op(XHCI_USBCMD, XHCI_CMD_HCRST, 0, 1000);
}

static int
sef_cb_init_fresh(int UNUSED(type), sef_init_info_t *UNUSED(info))
{
	xhci_probe();
	xhci_init();
	inputdriver_announce(INPUT_DEV_KBD | INPUT_DEV_MOUSE | INPUT_DEV_TABLET);
	process_events();
	service_ports();
	set_alarm();
	return OK;
}

/*
 * Stop the driver after a SIGTERM when no class driver (for example
 * usb_storage) has a device. At a system shutdown all drivers get SIGTERM
 * before the file systems are unmounted: the controller must stay until
 * usb_storage has written the data and ended its session (USB_RQ_DEINIT).
 */
static void
xhci_exit_if_idle(void)
{
	int i;

	if (!exiting)
		return;
	for (i = 0; i < MAX_DEVS; i++)
		if (devs[i].used && devs[i].driver != NONE)
			return;
	xhci_stop();
	inputdriver_terminate();
}

static void
sef_cb_signal_handler(int signo)
{
	if (signo != SIGTERM)
		return;
	exiting = TRUE;
	xhci_exit_if_idle();
}

int
main(void)
{
	sef_setcb_init_fresh(sef_cb_init_fresh);
	sef_setcb_signal_handler(sef_cb_signal_handler);
	sef_startup();

	inputdriver_task(&xhci_tab);
	return 0;
}
