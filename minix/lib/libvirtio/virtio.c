/*
 * Generic virtio library for MINIX 3
 *
 * Copyright (c) 2013, A. Welzel, <arne.welzel@gmail.com>
 *
 * This software is released under the BSD license. See the LICENSE file
 * included in the main directory of this source distribution for the
 * license terms and conditions.
 */

#define _SYSTEM 1

#include <assert.h>
#include <errno.h>				/* for OK... */
#include <string.h>				/* memset() */
#include <stdlib.h>				/* malloc() */

#include <machine/pci.h>			/* PCI_ILR, PCI_BAR... */
#include <machine/vmparam.h>			/* PAGE_SIZE */

#include <minix/syslib.h>			/* umap, vumap, alloc_..*/
#include <minix/vm.h>				/* vm_map_phys() */
#include <sys/mman.h>				/* MAP_FAILED */
#include <minix/sysutil.h>			/* panic(), at least */
#include <minix/virtio.h>			/* virtio system include */

#include "virtio_ring.h"			/* virtio types / helper */

/*
 * About transports:
 *
 * The library drives two kinds of virtio PCI devices:
 *
 *  - Legacy (and transitional) devices, with PCI device IDs 0x1000-0x103F.
 *    All registers are in I/O space at BAR 0. The existing drivers (blk,
 *    net) were written for this interface, so the library uses it whenever
 *    a device offers it.
 *
 *  - Modern (virtio 1.0) devices, with PCI device IDs 0x1040 and up. These
 *    devices have no legacy interface (for example vhost-user-fs). Their
 *    registers are memory mapped; vendor-specific PCI capabilities tell
 *    where the common, notification, ISR and device configuration areas
 *    are. The library negotiates VIRTIO_F_VERSION_1 for these devices.
 *
 * The functions tr_*() below hide the difference from the rest of the file.
 */

/* Legacy register layout (I/O space, BAR 0). */
#define LEGACY_HOST_F_OFF			0x0000
#define LEGACY_GUEST_F_OFF			0x0004
#define LEGACY_QADDR_OFF			0x0008
#define LEGACY_QSIZE_OFF			0x000C
#define LEGACY_QSEL_OFF				0x000E
#define LEGACY_QNOTIFY_OFF			0x0010
#define LEGACY_DEV_STATUS_OFF			0x0012
#define LEGACY_ISR_STATUS_OFF			0x0013
#define LEGACY_DEV_SPECIFIC_OFF			0x0014
/* if msi is enabled, device specific headers shift by 4 */
#define LEGACY_MSI_ADD_OFF			0x0004

/* PCI IDs */
#define VIRTIO_LEGACY_DID_FIRST			0x1000
#define VIRTIO_LEGACY_DID_LAST			0x103F
#define VIRTIO_MODERN_DID_BASE			0x1040

/* Modern: vendor-specific PCI capability (struct virtio_pci_cap). */
#define PCI_CAP_ID_VNDR				0x09
#define VIRTIO_PCI_CAP_CFG_TYPE			3	/* offsets in cap */
#define VIRTIO_PCI_CAP_BAR			4
#define VIRTIO_PCI_CAP_OFFSET			8
#define VIRTIO_PCI_CAP_LENGTH			12
#define VIRTIO_PCI_CAP_NOTIFY_MULT		16
#define VIRTIO_PCI_CAP_COMMON_CFG		1	/* cfg_type values */
#define VIRTIO_PCI_CAP_NOTIFY_CFG		2
#define VIRTIO_PCI_CAP_ISR_CFG			3
#define VIRTIO_PCI_CAP_DEVICE_CFG		4

/* Modern: common configuration structure (struct virtio_pci_common_cfg). */
#define COMMON_DFSELECT				0x00
#define COMMON_DF				0x04
#define COMMON_GFSELECT				0x08
#define COMMON_GF				0x0C
#define COMMON_MSIX				0x10
#define COMMON_NUMQ				0x12
#define COMMON_STATUS				0x14
#define COMMON_CFGGEN				0x15
#define COMMON_Q_SELECT				0x16
#define COMMON_Q_SIZE				0x18
#define COMMON_Q_MSIX				0x1A
#define COMMON_Q_ENABLE				0x1C
#define COMMON_Q_NOFF				0x1E
#define COMMON_Q_DESCLO				0x20
#define COMMON_Q_DESCHI				0x24
#define COMMON_Q_AVAILLO			0x28
#define COMMON_Q_AVAILHI			0x2C
#define COMMON_Q_USEDLO				0x30
#define COMMON_Q_USEDHI				0x34

#define VIRTIO_MSI_NO_VECTOR			0xFFFF
#define PCI_NUM_BARS				6

/*
 * About indirect descriptors:
 *
 * For each possible thread, a single indirect descriptor table is allocated.
 * If using direct descriptors would lead to the situation that another thread
 * might not be able to add another descriptor to the ring, indirect descriptors
 * are used.
 *
 * Indirect descriptors are pre-allocated. Each alloc_contig() call involves a
 * kernel call which is critical for performance.
 *
 * The size of indirect descriptor tables is chosen based on MAPVEC_NR. A driver
 * using this library should never add more than
 *
 *    MAPVEC_NR + MAPVEC_NR / 2
 *
 * descriptors to a queue as this represent the maximum size of an indirect
 * descriptor table.
 */

struct indirect_desc_table {
	int in_use;
	struct vring_desc *descs;
	phys_bytes paddr;
	size_t len;
};

struct virtio_queue {

	void *vaddr;				/* virtual addr of ring */
	phys_bytes paddr;			/* physical addr of ring */
	u32_t page;				/* physical guest page */

	u16_t num;				/* number of descriptors */
	u32_t ring_size;			/* size of ring in bytes */
	struct vring vring;

	u16_t free_num;				/* free descriptors */
	u16_t free_head;			/* next free descriptor */
	u16_t free_tail;			/* last free descriptor */
	u16_t last_used;			/* we checked in used */

	volatile u16_t *notify;			/* modern: notify register */

	void **data;				/* points to pointers */
};

struct virtio_device {

	const char *name;			/* for debugging */

	int modern;				/* virtio 1.0 transport? */

	u16_t  port;				/* legacy: io port */

	volatile u8_t *common;			/* modern: common config */
	volatile u8_t *notify_base;		/* modern: notify area */
	u32_t notify_mult;			/* modern: notify offset unit */
	volatile u8_t *isr;			/* modern: ISR status */
	volatile u8_t *devcfg;			/* modern: device config */
	void *bar_vaddr[PCI_NUM_BARS];		/* modern: mapped BARs */
	u32_t bar_size[PCI_NUM_BARS];

	struct virtio_feature *features;	/* host / guest features */
	u8_t num_features;			/* max 32 */

	struct virtio_queue *queues;		/* our queues */
	u16_t num_queues;

	int irq;				/* interrupt line */
	int irq_hook;				/* hook id */
	int irq_registered;			/* IRQ policy set? */
	int msi;				/* is MSI enabled? */

	int threads;				/* max number of threads */

	struct indirect_desc_table *indirect;	/* indirect descriptor tables */
	int num_indirect;
};

static int is_matching_device(u16_t type, u16_t vid, u16_t did, u16_t sdid);
static int init_device(int devind, struct virtio_device *dev);
static int init_legacy_device(int devind, struct virtio_device *dev);
static int init_modern_device(int devind, struct virtio_device *dev);
static int init_phys_queues(struct virtio_device *dev);
static int exchange_features(struct virtio_device *dev);
static int alloc_phys_queue(struct virtio_queue *q);
static void free_phys_queue(struct virtio_queue *q);
static void init_phys_queue(struct virtio_queue *q);
static int init_indirect_desc_table(struct indirect_desc_table *desc);
static int init_indirect_desc_tables(struct virtio_device *dev);
static void virtio_irq_register(struct virtio_device *dev);
static void virtio_irq_unregister(struct virtio_device *dev);
static int wants_kick(struct virtio_queue *q);
static void kick_queue(struct virtio_device *dev, int qidx);
static void unmap_bars(struct virtio_device *dev);

static u8_t tr_get_status(struct virtio_device *dev);
static void tr_set_status(struct virtio_device *dev, u8_t status);
static void tr_reset(struct virtio_device *dev);
static u64_t tr_host_features(struct virtio_device *dev);
static void tr_set_guest_features(struct virtio_device *dev, u64_t features);
static u16_t tr_queue_size(struct virtio_device *dev, int qidx);
static int tr_queue_activate(struct virtio_device *dev, int qidx,
	struct virtio_queue *q);
static void tr_notify(struct virtio_device *dev, int qidx);
static u8_t tr_read_isr(struct virtio_device *dev);

struct virtio_device *
virtio_setup_device(u16_t type, const char *name,
		struct virtio_feature *features, int num_features,
		int threads, int skip)
{
	int r, devind;
	u16_t vid, did, sdid;
	struct virtio_device *ret;

	/* bogus values? */
	if (skip < 0 || name == NULL || num_features < 0 || threads <= 0)
		return NULL;

	pci_init();

	r = pci_first_dev(&devind, &vid, &did);

	while (r > 0) {
		sdid = pci_attr_r16(devind, PCI_SUBDID);
		if (is_matching_device(type, vid, did, sdid)) {

			/* this is the device we are looking for */
			if (skip == 0)
				break;

			skip--;
		}

		r = pci_next_dev(&devind, &vid, &did);
	}

	/* pci_[first|next_dev()] return 0 if no device was found */
	if (r == 0 || skip > 0)
		return NULL;

	/* allocate and set known info about the device */
	ret = malloc(sizeof(*ret));

	if (ret == NULL)
		return NULL;

	/* Prepare virtio_device intance */
	memset(ret, 0, sizeof(*ret));
	ret->name = name;
	ret->features = features;
	ret->num_features = num_features;
	ret->threads = threads;
	/* see comment in the beginning of this file */
	ret->num_indirect = threads;

	if (init_device(devind, ret) != OK) {
		printf("%s: Could not initialize device\n", ret->name);
		free(ret);
		return NULL;
	}

	/* Ack the device */
	tr_set_status(ret, VIRTIO_STATUS_ACK);
	tr_set_status(ret, VIRTIO_STATUS_ACK | VIRTIO_STATUS_DRV);

	if (exchange_features(ret) != OK) {
		printf("%s: Could not exchange features\n", ret->name);
		goto err;
	}

	if (init_indirect_desc_tables(ret) != OK) {
		printf("%s: Could not initialize indirect tables\n", ret->name);
		goto err;
	}

	return ret;

/* Error path */
err:
	tr_set_status(ret, VIRTIO_STATUS_FAIL);
	unmap_bars(ret);
	free(ret);
	return NULL;
}

static int
init_device(int devind, struct virtio_device *dev)
{
	u16_t did;
	int r;

	pci_reserve(devind);

	did = pci_attr_r16(devind, PCI_DID);
	dev->modern = (did >= VIRTIO_MODERN_DID_BASE);

	if (dev->modern)
		r = init_modern_device(devind, dev);
	else
		r = init_legacy_device(devind, dev);

	if (r != OK)
		return r;

	/* Reset the device */
	tr_reset(dev);

	/* Read IRQ line */
	dev->irq = pci_attr_r8(devind, PCI_ILR);

	return OK;
}

static int
init_legacy_device(int devind, struct virtio_device *dev)
{
	phys_bytes base, size;
	int iof, r;

	if ((r = pci_get_bar(devind, PCI_BAR, &base, &size, &iof)) != OK) {
		printf("%s: Could not get BAR (%d)\n", dev->name, r);
		return r;
	}

	if (!iof) {
		printf("%s: PCI not IO space?\n", dev->name);
		return EINVAL;
	}

	if (base & 0xFFFF0000) {
		printf("%s: IO port weird (%08lx)\n", dev->name,
		    (unsigned long)base);
		return EINVAL;
	}

	/* store the I/O port */
	dev->port = base;

	return OK;
}

/*
 * Map the BAR that a modern capability points to, and return the virtual
 * address of the structure at the given offset in it.
 */
static volatile u8_t *
map_cap(int devind, struct virtio_device *dev, int bar, u32_t offset,
	u32_t length)
{
	phys_bytes base, size;
	int iof, r;

	if (bar < 0 || bar >= PCI_NUM_BARS)
		return NULL;

	if (dev->bar_vaddr[bar] == NULL) {
		r = pci_get_bar(devind, PCI_BAR + 4 * bar, &base, &size, &iof);
		if (r != OK || iof) {
			printf("%s: BAR %d is not usable memory (%d)\n",
				dev->name, bar, r);
			return NULL;
		}

		dev->bar_vaddr[bar] = vm_map_phys(SELF, (void *)(uintptr_t)base, size);
		if (dev->bar_vaddr[bar] == MAP_FAILED) {
			printf("%s: Could not map BAR %d\n", dev->name, bar);
			dev->bar_vaddr[bar] = NULL;
			return NULL;
		}
		dev->bar_size[bar] = size;
	}

	if (offset + length > dev->bar_size[bar] || offset + length < offset)
		return NULL;

	return (volatile u8_t *)dev->bar_vaddr[bar] + offset;
}

static int
init_modern_device(int devind, struct virtio_device *dev)
{
	u8_t pos, type, bar;
	u32_t offset, length;
	volatile u8_t *ptr;
	int loops;

	/* Make sure that memory space and bus mastering are enabled. */
	pci_attr_w16(devind, PCI_CR, pci_attr_r16(devind, PCI_CR) |
		PCI_CR_MEM_EN | PCI_CR_MAST_EN);

	if (!(pci_attr_r16(devind, PCI_SR) & PSR_CAPPTR)) {
		printf("%s: device has no capability list\n", dev->name);
		return EINVAL;
	}

	/* Walk the capability list; at most 48 entries fit in config space. */
	pos = pci_attr_r8(devind, PCI_CAPPTR) & ~3;
	for (loops = 0; pos != 0 && loops < 48; loops++) {
		if (pci_attr_r8(devind, pos) != PCI_CAP_ID_VNDR)
			goto next;

		type = pci_attr_r8(devind, pos + VIRTIO_PCI_CAP_CFG_TYPE);
		bar = pci_attr_r8(devind, pos + VIRTIO_PCI_CAP_BAR);
		offset = pci_attr_r32(devind, pos + VIRTIO_PCI_CAP_OFFSET);
		length = pci_attr_r32(devind, pos + VIRTIO_PCI_CAP_LENGTH);

		/* Use the first capability of each type (see the spec). */
		switch (type) {
		case VIRTIO_PCI_CAP_COMMON_CFG:
		case VIRTIO_PCI_CAP_NOTIFY_CFG:
		case VIRTIO_PCI_CAP_ISR_CFG:
		case VIRTIO_PCI_CAP_DEVICE_CFG:
			break;
		default:
			goto next;
		}

		if ((type == VIRTIO_PCI_CAP_COMMON_CFG && dev->common) ||
		    (type == VIRTIO_PCI_CAP_NOTIFY_CFG && dev->notify_base) ||
		    (type == VIRTIO_PCI_CAP_ISR_CFG && dev->isr) ||
		    (type == VIRTIO_PCI_CAP_DEVICE_CFG && dev->devcfg))
			goto next;

		if ((ptr = map_cap(devind, dev, bar, offset, length)) == NULL)
			goto next;

		switch (type) {
		case VIRTIO_PCI_CAP_COMMON_CFG:
			dev->common = ptr;
			break;
		case VIRTIO_PCI_CAP_NOTIFY_CFG:
			dev->notify_base = ptr;
			dev->notify_mult = pci_attr_r32(devind,
				pos + VIRTIO_PCI_CAP_NOTIFY_MULT);
			break;
		case VIRTIO_PCI_CAP_ISR_CFG:
			dev->isr = ptr;
			break;
		case VIRTIO_PCI_CAP_DEVICE_CFG:
			dev->devcfg = ptr;
			break;
		}
next:
		pos = pci_attr_r8(devind, pos + 1) & ~3;
	}

	if (!dev->common || !dev->notify_base || !dev->isr) {
		printf("%s: modern device lacks required capabilities\n",
			dev->name);
		unmap_bars(dev);
		return EINVAL;
	}

	return OK;
}

static void
unmap_bars(struct virtio_device *dev)
{
	int i;

	for (i = 0; i < PCI_NUM_BARS; i++) {
		if (dev->bar_vaddr[i] != NULL)
			vm_unmap_phys(SELF, dev->bar_vaddr[i],
				dev->bar_size[i]);
		dev->bar_vaddr[i] = NULL;
	}
	dev->common = dev->notify_base = dev->isr = dev->devcfg = NULL;
}

static int
exchange_features(struct virtio_device *dev)
{
	u64_t guest_features = 0, host_features;
	struct virtio_feature *f;

	host_features = tr_host_features(dev);

	for (int i = 0; i < dev->num_features; i++) {
		f = &dev->features[i];

		/* prepare the features the driver supports */
		guest_features |= ((u64_t)f->guest_support << f->bit);

		/* just load the host feature int the struct */
		f->host_support = ((host_features >> f->bit) & 1);
	}

	if (dev->modern) {
		if (!((host_features >> VIRTIO_F_VERSION_1) & 1)) {
			printf("%s: modern device without VERSION_1\n",
				dev->name);
			return EINVAL;
		}
		guest_features |= (u64_t)1 << VIRTIO_F_VERSION_1;
	}

	/* Only offer what the host supports. */
	guest_features &= host_features;

	/* let the device know about our features */
	tr_set_guest_features(dev, guest_features);

	if (dev->modern) {
		tr_set_status(dev, tr_get_status(dev) |
			VIRTIO_STATUS_FEATURES_OK);
		if (!(tr_get_status(dev) & VIRTIO_STATUS_FEATURES_OK)) {
			printf("%s: device did not accept features\n",
				dev->name);
			return EINVAL;
		}
	}

	return OK;
}

int
virtio_alloc_queues(struct virtio_device *dev, int num_queues)
{
	int r = OK;

	assert(dev != NULL);

	/* Assume there's no device with more than 256 queues */
	if (num_queues < 0 || num_queues > 256)
		return EINVAL;

	dev->num_queues = num_queues;
	/* allocate queue memory */
	dev->queues = malloc(num_queues * sizeof(dev->queues[0]));

	if (dev->queues == NULL)
		return ENOMEM;

	memset(dev->queues, 0, num_queues * sizeof(dev->queues[0]));

	if ((r = init_phys_queues(dev)) != OK) {
		printf("%s: Could not initialize queues (%d)\n", dev->name, r);
		free(dev->queues);
		dev->queues = NULL;
	}

	return r;
}

static int
init_phys_queues(struct virtio_device *dev)
{
	/* Initialize all queues */
	int i, j, r;
	struct virtio_queue *q;

	for (i = 0; i < dev->num_queues; i++) {
		q = &dev->queues[i];
		q->num = tr_queue_size(dev, i);

		if (q->num == 0 || (q->num & (q->num - 1))) {
			printf("%s: Queue %d num=%d not ^2\n", dev->name, i,
							     q->num);
			r = EINVAL;
			goto free_phys_queues;
		}

		if ((r = alloc_phys_queue(q)) != OK)
			goto free_phys_queues;

		init_phys_queue(q);

		/* Let the host know where the queue is */
		if ((r = tr_queue_activate(dev, i, q)) != OK) {
			free_phys_queue(q);
			goto free_phys_queues;
		}
	}

	return OK;

/* Error path */
free_phys_queues:
	for (j = 0; j < i; j++)
		free_phys_queue(&dev->queues[j]);

	return r;
}

static int
alloc_phys_queue(struct virtio_queue *q)
{
	assert(q != NULL);

	/* How much memory do we need? */
	q->ring_size = vring_size(q->num, PAGE_SIZE);

	q->vaddr = alloc_contig(q->ring_size, AC_ALIGN4K, &q->paddr);

	if (q->vaddr == NULL)
		return ENOMEM;

	q->data = alloc_contig(sizeof(q->data[0]) * q->num, AC_ALIGN4K, NULL);

	if (q->data == NULL) {
		free_contig(q->vaddr, q->ring_size);
		q->vaddr = NULL;
		q->paddr = 0;
		return ENOMEM;
	}

	return OK;
}

void
virtio_device_ready(struct virtio_device *dev)
{
	assert(dev != NULL);

	/* Register IRQ line */
	virtio_irq_register(dev);

	/* Driver is ready to go! */
	tr_set_status(dev, tr_get_status(dev) | VIRTIO_STATUS_DRV_OK);
}

void
virtio_free_queues(struct virtio_device *dev)
{
	int i;
	assert(dev != NULL);
	assert(dev->queues != NULL);
	assert(dev->num_queues > 0);

	for (i = 0; i < dev->num_queues; i++)
		free_phys_queue(&dev->queues[i]);

	dev->num_queues = 0;
	dev->queues = NULL;
}

static void
free_phys_queue(struct virtio_queue *q)
{
	assert(q != NULL);
	assert(q->vaddr != NULL);

	free_contig(q->vaddr, q->ring_size);
	q->vaddr = NULL;
	q->paddr = 0;
	free_contig(q->data, sizeof(q->data[0]) * q->num);
	q->num = 0;
	q->data = NULL;
}

static void
init_phys_queue(struct virtio_queue *q)
{
	memset(q->vaddr, 0, q->ring_size);
	memset(q->data, 0, sizeof(q->data[0]) * q->num);

	/* physical page in guest */
	q->page = q->paddr / PAGE_SIZE;

	/* Set pointers in q->vring according to size */
	vring_init(&q->vring, q->num, q->vaddr, PAGE_SIZE);

	/* Everything's free at this point */
	for (int i = 0; i < q->num; i++) {
		q->vring.desc[i].flags = VRING_DESC_F_NEXT;
		q->vring.desc[i].next = (i + 1) & (q->num - 1);
	}

	q->free_num = q->num;
	q->free_head = 0;
	q->free_tail = q->num - 1;
	q->last_used = 0;

	return;
}

void
virtio_free_device(struct virtio_device *dev)
{
	int i;
	struct indirect_desc_table *desc;

	assert(dev != NULL);

	assert(dev->num_indirect > 0);

	for (i = 0; i < dev->num_indirect; i++) {
		desc = &dev->indirect[i];
		free_contig(desc->descs, desc->len);
	}

	dev->num_indirect = 0;

	assert(dev->indirect != NULL);
	free(dev->indirect);
	dev->indirect = NULL;

	unmap_bars(dev);
	free(dev);
}

static int
init_indirect_desc_table(struct indirect_desc_table *desc)
{
	desc->in_use = 0;
	desc->len = (MAPVEC_NR + MAPVEC_NR / 2) * sizeof(struct vring_desc);

	desc->descs = alloc_contig(desc->len, AC_ALIGN4K, &desc->paddr);

	if (desc->descs == NULL)
		return ENOMEM;

	memset(desc->descs, 0, desc->len);

	return OK;
}

static int
init_indirect_desc_tables(struct virtio_device *dev)
{
	int i, j, r;
	struct indirect_desc_table *desc;

	dev->indirect = malloc(dev->num_indirect * sizeof(dev->indirect[0]));

	if (dev->indirect == NULL) {
		printf("%s: Could not allocate indirect tables\n", dev->name);
		return ENOMEM;
	}

	memset(dev->indirect, 0, dev->num_indirect* sizeof(dev->indirect[0]));

	for (i = 0; i < dev->num_indirect; i++) {
		desc = &dev->indirect[i];
		if ((r = init_indirect_desc_table(desc)) != OK) {

			/* error path */
			for (j = 0; j < i; j++) {
				desc = &dev->indirect[j];
				free_contig(desc->descs, desc->len);
			}

			free(dev->indirect);

			return r;
		}
	}

	return OK;
}

static void
clear_indirect_table(struct virtio_device *dev, struct vring_desc *vd)
{
	int i;
	struct indirect_desc_table *desc;

	assert(vd->len > 0);
	assert(vd->flags & VRING_DESC_F_INDIRECT);
	vd->flags = vd->flags & ~VRING_DESC_F_INDIRECT;
	vd->len = 0;;

	for (i = 0; i < dev->num_indirect; i++) {
		desc = &dev->indirect[i];

		if (desc->paddr == vd->addr) {
			assert(desc->in_use);
			desc->in_use = 0;
			break;
		}
	}

	if (i >= dev->num_indirect)
		panic("Could not clear indirect descriptor table ");
}


inline static void
use_vring_desc(struct vring_desc *vd, struct vumap_phys *vp)
{
	vd->addr = vp->vp_addr & ~1UL;
	vd->len = vp->vp_size;
	vd->flags = VRING_DESC_F_NEXT;

	if (vp->vp_addr & 1)
		vd->flags |= VRING_DESC_F_WRITE;
}

static void
set_indirect_descriptors(struct virtio_device *dev, struct virtio_queue *q,
	struct vumap_phys *bufs, size_t num)
{
	/* Indirect descriptor tables are simply filled from left to right */
	int i;
	struct indirect_desc_table *desc;
	struct vring *vring = &q->vring;
	struct vring_desc *vd, *ivd = NULL;

	if (0 == num)
		return;

	/* Find the first unused indirect descriptor table */
	for (i = 0; i < dev->num_indirect; i++) {
		desc = &dev->indirect[i];

		/* If an unused indirect descriptor table was found,
		 * mark it as being used and exit the loop.
		 */
		if (!desc->in_use) {
			desc->in_use = 1;
			break;
		}
	}

	/* Sanity check */
	if (i >= dev->num_indirect)
		panic("No indirect descriptor tables left");

	/* For indirect descriptor tables, only a single descriptor from
	 * the main ring is used.
	 */
	vd = &vring->desc[q->free_head];
	vd->flags = VRING_DESC_F_INDIRECT;
	vd->addr = desc->paddr;
	vd->len = num * sizeof(desc->descs[0]);

	/* Initialize the descriptors in the indirect descriptor table */
	for (i = 0; i < (int)num; i++) {
		ivd = &desc->descs[i];

		use_vring_desc(ivd, &bufs[i]);
		ivd->next = i + 1;
	}

	/* Unset the next bit of the last descriptor */
	if (NULL != ivd)
		ivd->flags = ivd->flags & ~VRING_DESC_F_NEXT;

	/* Update queue, only a single descriptor was used */
	q->free_num -= 1;
	q->free_head = vd->next;
}

static void
set_direct_descriptors(struct virtio_queue *q, struct vumap_phys *bufs,
	size_t num)
{
	u16_t i;
	size_t count;
	struct vring *vring = &q->vring;
	struct vring_desc *vd;

	if (0 == num)
		return;

	for (i = q->free_head, count = 0; count < num; count++) {

		/* The next free descriptor */
		vd = &vring->desc[i];

		/* The descriptor is linked in the free list, so
		 * it always has the next bit set.
		 */
		assert(vd->flags & VRING_DESC_F_NEXT);

		use_vring_desc(vd, &bufs[count]);
		i = vd->next;
	}

	/* Unset the next bit of the last descriptor */
	vd->flags = vd->flags & ~VRING_DESC_F_NEXT;

	/* Update queue */
	q->free_num -= num;
	q->free_head = i;
}

int
virtio_to_queue(struct virtio_device *dev, int qidx, struct vumap_phys *bufs,
	size_t num, void *data)
{
	u16_t free_first;
	int left;
	struct virtio_queue *q = &dev->queues[qidx];
	struct vring *vring = &q->vring;

	assert(0 <= qidx && qidx < dev->num_queues);

	if (!data)
		panic("%s: NULL data received queue %d", dev->name, qidx);

	free_first = q->free_head;

	left = (int)q->free_num - (int)num;

	if (left < dev->threads)
		set_indirect_descriptors(dev, q, bufs, num);
	else
		set_direct_descriptors(q, bufs, num);

	/* Next index for host is old free_head */
	vring->avail->ring[vring->avail->idx % q->num] = free_first;

	/* Provided by the caller to identify this slot */
	q->data[free_first] = data;

	/* Make sure the host sees the new descriptors */
	__insn_barrier();

	/* advance last idx */
	vring->avail->idx += 1;

	/* Make sure the host sees the avail->idx */
	__insn_barrier();

	/* kick it! */
	kick_queue(dev, qidx);
	return 0;
}

int
virtio_from_queue(struct virtio_device *dev, int qidx, void **data,
	size_t *len)
{
	struct virtio_queue *q;
	struct vring *vring;
	struct vring_used_elem *uel;
	struct vring_desc *vd;
	int count = 0;
	u16_t idx;
	u16_t used_idx;

	assert(0 <= qidx && qidx < dev->num_queues);

	q = &dev->queues[qidx];
	vring = &q->vring;

	/* Make sure we see changes done by the host */
	__insn_barrier();

	/* The index from the host */
	used_idx = vring->used->idx % q->num;

	/* We already saw this one, nothing to do here */
	if (q->last_used == used_idx)
		return -1;

	/* Get the vring_used element */
	uel = &q->vring.used->ring[q->last_used];

	/* Update the last used element */
	q->last_used = (q->last_used + 1) % q->num;

	/* index of the used element */
	idx = uel->id % q->num;

	assert(q->data[idx] != NULL);

	/* Get the descriptor */
	vd = &vring->desc[idx];

	/* Unconditionally set the tail->next to the first used one */
	assert(vring->desc[q->free_tail].flags & VRING_DESC_F_NEXT);
	vring->desc[q->free_tail].next = idx;

	/* Find the last index, eventually there has to be one
	 * without a the next flag.
	 *
	 * FIXME: Protect from endless loop
	 */
	while (vd->flags & VRING_DESC_F_NEXT) {

		if (vd->flags & VRING_DESC_F_INDIRECT)
			clear_indirect_table(dev, vd);

		idx = vd->next;
		vd = &vring->desc[idx];
		count++;
	}

	/* Didn't count the last one */
	count++;

	if (vd->flags & VRING_DESC_F_INDIRECT)
		clear_indirect_table(dev, vd);

	/* idx points to the tail now, update the queue */
	q->free_tail = idx;
	assert(!(vd->flags & VRING_DESC_F_NEXT));

	/* We can always connect the tail with the head */
	vring->desc[q->free_tail].next = q->free_head;
	vring->desc[q->free_tail].flags = VRING_DESC_F_NEXT;

	q->free_num += count;

	assert(q->free_num <= q->num);

	*data = q->data[uel->id];
	q->data[uel->id] = NULL;

	if (len != NULL)
		*len = uel->len;

	return 0;
}

int
virtio_had_irq(struct virtio_device *dev)
{
	return tr_read_isr(dev) & 1;
}

void
virtio_reset_device(struct virtio_device *dev)
{
	virtio_irq_unregister(dev);
	tr_reset(dev);
}


void
virtio_irq_enable(struct virtio_device *dev)
{
	int r;
	if ((r = sys_irqenable(&dev->irq_hook)) != OK)
		panic("%s Unable to enable IRQ %d", dev->name, r);
}

void
virtio_irq_disable(struct virtio_device *dev)
{
	int r;
	if ((r = sys_irqdisable(&dev->irq_hook)) != OK)
		panic("%s: Unable to disable IRQ %d", dev->name, r);
}

static int
wants_kick(struct virtio_queue *q)
{
	assert(q != NULL);
	return !(q->vring.used->flags & VRING_USED_F_NO_NOTIFY);
}

static void
kick_queue(struct virtio_device *dev, int qidx)
{
	assert(0 <= qidx && qidx < dev->num_queues);

	if (wants_kick(&dev->queues[qidx]))
		tr_notify(dev, qidx);

	return;
}

static int
is_matching_device(u16_t type, u16_t vid, u16_t did, u16_t sdid)
{
	if (vid != VIRTIO_VENDOR_ID)
		return 0;

	/* Legacy and transitional devices: the subsystem ID is the type. */
	if (did >= VIRTIO_LEGACY_DID_FIRST && did <= VIRTIO_LEGACY_DID_LAST)
		return sdid == type;

	/* Modern devices: the device ID is 0x1040 plus the type. */
	return did == VIRTIO_MODERN_DID_BASE + type;
}

int
virtio_is_modern(struct virtio_device *dev)
{
	return dev->modern;
}

static void
virtio_irq_register(struct virtio_device *dev)
{
	int r;
	if ((r = sys_irqsetpolicy(dev->irq, 0, &dev->irq_hook)) != OK)
		panic("%s: Unable to register IRQ %d", dev->name, r);
	dev->irq_registered = 1;
}

static void
virtio_irq_unregister(struct virtio_device *dev)
{
	int r;

	/* A device that never became ready has no IRQ policy. */
	if (!dev->irq_registered)
		return;
	if ((r = sys_irqrmpolicy(&dev->irq_hook)) != OK)
		panic("%s: Unable to unregister IRQ %d", dev->name, r);
	dev->irq_registered = 0;
}

static int
_supports(struct virtio_device *dev, int bit, int host)
{
	for (int i = 0; i < dev->num_features; i++) {
		struct virtio_feature *f = &dev->features[i];

		if (f->bit == bit)
			return host ? f->host_support : f->guest_support;
	}

	panic("%s: Feature not found bit=%d", dev->name, bit);
}

int
virtio_host_supports(struct virtio_device *dev, int bit)
{
	return _supports(dev, bit, 1);
}

int
virtio_guest_supports(struct virtio_device *dev, int bit)
{
	return _supports(dev, bit, 0);
}


/* Legacy transport: I/O port accessors. */
#define LEGACY_READ_XX(xx, suff)					\
static u##xx##_t							\
legacy_read##xx(struct virtio_device *dev, i32_t off)			\
{									\
	int r;								\
	u32_t ret;							\
	if ((r = sys_in##suff(dev->port + off, &ret)) != OK)		\
		panic("%s: Read failed %d %d r=%d", dev->name,		\
						    dev->port,		\
						    off,		\
						    r);			\
									\
	return ret;							\
}

LEGACY_READ_XX(32, l)
LEGACY_READ_XX(16, w)
LEGACY_READ_XX(8, b)

#define LEGACY_WRITE_XX(xx, suff)					\
static void								\
legacy_write##xx(struct virtio_device *dev, i32_t off, u##xx##_t val)	\
{									\
	int r;								\
	if ((r = sys_out##suff(dev->port + off, val)) != OK)		\
		panic("%s: Write failed %d %d r=%d", dev->name,		\
						     dev->port,		\
						     off,		\
						     r);		\
}

LEGACY_WRITE_XX(32, l)
LEGACY_WRITE_XX(16, w)
LEGACY_WRITE_XX(8, b)

/* Modern transport: memory mapped accessors. */
#define MMIO(type, base, off)	(*(volatile type *)((base) + (off)))

static u8_t
tr_get_status(struct virtio_device *dev)
{
	if (dev->modern)
		return MMIO(u8_t, dev->common, COMMON_STATUS);
	return legacy_read8(dev, LEGACY_DEV_STATUS_OFF);
}

static void
tr_set_status(struct virtio_device *dev, u8_t status)
{
	if (dev->modern)
		MMIO(u8_t, dev->common, COMMON_STATUS) = status;
	else
		legacy_write8(dev, LEGACY_DEV_STATUS_OFF, status);
}

static void
tr_reset(struct virtio_device *dev)
{
	tr_set_status(dev, 0);

	/* A modern device can take some time to reset (spec 4.1.4.3.2). */
	for (int i = 0; dev->modern && tr_get_status(dev) != 0; i++) {
		if (i == 1000)
			panic("%s: device does not reset", dev->name);
		micro_delay(1000);
	}
}

static u64_t
tr_host_features(struct virtio_device *dev)
{
	u32_t lo, hi;

	if (!dev->modern)
		return legacy_read32(dev, LEGACY_HOST_F_OFF);

	MMIO(u32_t, dev->common, COMMON_DFSELECT) = 0;
	lo = MMIO(u32_t, dev->common, COMMON_DF);
	MMIO(u32_t, dev->common, COMMON_DFSELECT) = 1;
	hi = MMIO(u32_t, dev->common, COMMON_DF);
	return ((u64_t)hi << 32) | lo;
}

static void
tr_set_guest_features(struct virtio_device *dev, u64_t features)
{
	if (!dev->modern) {
		legacy_write32(dev, LEGACY_GUEST_F_OFF, (u32_t)features);
		return;
	}

	MMIO(u32_t, dev->common, COMMON_GFSELECT) = 0;
	MMIO(u32_t, dev->common, COMMON_GF) = (u32_t)features;
	MMIO(u32_t, dev->common, COMMON_GFSELECT) = 1;
	MMIO(u32_t, dev->common, COMMON_GF) = (u32_t)(features >> 32);
}

static u16_t
tr_queue_size(struct virtio_device *dev, int qidx)
{
	if (!dev->modern) {
		legacy_write16(dev, LEGACY_QSEL_OFF, qidx);
		return legacy_read16(dev, LEGACY_QSIZE_OFF);
	}

	if (qidx >= MMIO(u16_t, dev->common, COMMON_NUMQ))
		return 0;
	MMIO(u16_t, dev->common, COMMON_Q_SELECT) = qidx;
	return MMIO(u16_t, dev->common, COMMON_Q_SIZE);
}

static void
mmio_write64(volatile u8_t *base, int lo_off, int hi_off, u64_t val)
{
	MMIO(u32_t, base, lo_off) = (u32_t)val;
	MMIO(u32_t, base, hi_off) = (u32_t)(val >> 32);
}

static int
tr_queue_activate(struct virtio_device *dev, int qidx, struct virtio_queue *q)
{
	u16_t noff;
	u32_t pos;

	if (!dev->modern) {
		legacy_write16(dev, LEGACY_QSEL_OFF, qidx);
		legacy_write32(dev, LEGACY_QADDR_OFF, q->page);
		return OK;
	}

	MMIO(u16_t, dev->common, COMMON_Q_SELECT) = qidx;
	MMIO(u16_t, dev->common, COMMON_Q_SIZE) = q->num;
	MMIO(u16_t, dev->common, COMMON_Q_MSIX) = VIRTIO_MSI_NO_VECTOR;

	/* The ring uses the legacy layout: all parts are in one block. */
	mmio_write64(dev->common, COMMON_Q_DESCLO, COMMON_Q_DESCHI,
		q->paddr);
	mmio_write64(dev->common, COMMON_Q_AVAILLO, COMMON_Q_AVAILHI,
		q->paddr + ((u8_t *)q->vring.avail - (u8_t *)q->vaddr));
	mmio_write64(dev->common, COMMON_Q_USEDLO, COMMON_Q_USEDHI,
		q->paddr + ((u8_t *)q->vring.used - (u8_t *)q->vaddr));

	noff = MMIO(u16_t, dev->common, COMMON_Q_NOFF);
	pos = (u32_t)noff * dev->notify_mult;
	q->notify = (volatile u16_t *)(dev->notify_base + pos);

	MMIO(u16_t, dev->common, COMMON_Q_ENABLE) = 1;
	return OK;
}

static void
tr_notify(struct virtio_device *dev, int qidx)
{
	if (dev->modern)
		*dev->queues[qidx].notify = qidx;
	else
		legacy_write16(dev, LEGACY_QNOTIFY_OFF, qidx);
}

static u8_t
tr_read_isr(struct virtio_device *dev)
{
	if (dev->modern)
		return *dev->isr;
	return legacy_read8(dev, LEGACY_ISR_STATUS_OFF);
}

/* Device specific configuration space. */
static i32_t
devcfg_offset(struct virtio_device *dev, i32_t off)
{
	off += LEGACY_DEV_SPECIFIC_OFF;
	if (dev->msi)
		off += LEGACY_MSI_ADD_OFF;
	return off;
}

#define VIRTIO_SREAD_XX(xx)						\
u##xx##_t								\
virtio_sread##xx(struct virtio_device *dev, i32_t off)			\
{									\
	if (dev->modern) {						\
		if (dev->devcfg == NULL)				\
			panic("%s: device has no config", dev->name);	\
		return MMIO(u##xx##_t, dev->devcfg, off);		\
	}								\
	return legacy_read##xx(dev, devcfg_offset(dev, off));		\
}

VIRTIO_SREAD_XX(32)
VIRTIO_SREAD_XX(16)
VIRTIO_SREAD_XX(8)

#define VIRTIO_SWRITE_XX(xx)						\
void									\
virtio_swrite##xx(struct virtio_device *dev, i32_t off, u##xx##_t val)	\
{									\
	if (dev->modern) {						\
		if (dev->devcfg == NULL)				\
			panic("%s: device has no config", dev->name);	\
		MMIO(u##xx##_t, dev->devcfg, off) = val;		\
		return;							\
	}								\
	legacy_write##xx(dev, devcfg_offset(dev, off), val);		\
}

VIRTIO_SWRITE_XX(32)
VIRTIO_SWRITE_XX(16)
VIRTIO_SWRITE_XX(8)
