/*
 * A FreeBSD driver for the "edu" PCI device of QEMU (vendor 0x1234, device
 * 0x11e8), compiled with the flags of the FreeBSD driver shim. edu_main.c
 * runs it as a system service. The driver checks the PCI bus of the shim:
 *   - probe and attach by vendor and device (pci_get_vendor/device),
 *   - the configuration space (pci_read_config) and a capability list,
 *   - the lookup functions: pci_find_bsf(), pci_find_class_from(),
 *     pci_find_base_class_from(), pci_find_bar() and is_pci_device(),
 *   - a memory BAR as a bus_space resource: the identification, the
 *     liveness and the factorial registers of the device,
 *   - an interrupt: the device raises it (register 0x60), the handler runs
 *     in the interrupt thread, reads the status (0x24) and acknowledges it
 *     (0x64), and wakes the attach function,
 *   - bus_dma(9) with the DMA engine of the device: memory from
 *     bus_dmamem_alloc() below the DMA limit of the device (28 bits),
 *     transfers in the two directions, and a buffer from malloc(9) that
 *     the tag cannot use directly (the tag requires an alignment of a
 *     page), thus the map copies it through a bounce buffer,
 *   - kernel memory: malloc(9) memory has physical pages before the
 *     driver touches it (vtophys()), and contigmalloc(9) memory below the
 *     DMA limit is physically contiguous and the device can use it,
 *   - bus_teardown_intr() and the release of the resources (detach).
 *
 * Kernel memory: the shim took malloc(9) memory from malloc(3) of libc.
 * The VM gives the pages of that memory at the first access, thus
 * vtophys() of a new buffer failed, and a driver that gives the address
 * to a device (a Linux driver with dma_map_single()) gave an address of
 * 0. The kernel memory of the shim is wired (MAP_PREALLOC).
 * The driver writes a "FAIL:" line for each failure.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/bus.h>
#include <sys/kernel.h>
#include <sys/lock.h>
#include <sys/malloc.h>
#include <sys/module.h>
#include <sys/mutex.h>
#include <sys/rman.h>

#include <vm/vm.h>
#include <vm/pmap.h>

#include <machine/bus.h>
#include <machine/resource.h>

#include <dev/pci/pcireg.h>
#include <dev/pci/pcivar.h>

#define EDU_VENDOR	0x1234
#define EDU_DEVICE	0x11e8

#define EDU_IDENT	0x00	/* 0xRRrr00ed: the version and 0xed */
#define EDU_LIVENESS	0x04	/* gives the inverse of the value written */
#define EDU_FACTORIAL	0x08	/* the value, then its factorial */
#define EDU_STATUS	0x20	/* bit 0: the factorial is in progress */
#define EDU_IRQ_STATUS	0x24
#define EDU_IRQ_RAISE	0x60
#define EDU_IRQ_ACK	0x64

#define EDU_DMA_SRC	0x80
#define EDU_DMA_DST	0x88
#define EDU_DMA_COUNT	0x90
#define EDU_DMA_CMD	0x98
#define EDU_DMA_START	0x01
#define EDU_DMA_TO_RAM	0x02	/* from the device to the memory */
#define EDU_DMA_IRQ	0x04	/* raise EDU_IRQ_DMA at the end */
#define EDU_IRQ_DMA	0x100
#define EDU_DMA_BUF	0x40000	/* the buffer of the device */
#define EDU_DMA_MASK	((1UL << 28) - 1)
#define EDU_DMA_LEN	1024

#define EDU_IRQ_VALUE	0x5a5a0001

/* The results for edu_main.c. */
int		 edu_failures;
int		 edu_attached;
int		 edu_interrupts;
unsigned long	 edu_bar_phys, edu_bar_size;
int		 edu_irq;

struct edu_softc {
	device_t	 dev;
	struct resource	*mem;
	struct resource	*irq;
	void		*intr;
	int		 mem_rid, irq_rid;
	struct mtx	 mtx;
	uint32_t	 irq_status;	/* the status that the handler read */
};

#define FAIL(...) do {						\
	printf("FAIL: " __VA_ARGS__);				\
	edu_failures++;						\
} while (0)

static void
edu_intr(void *arg)
{
	struct edu_softc *sc = arg;
	uint32_t status;

	status = bus_read_4(sc->mem, EDU_IRQ_STATUS);
	bus_write_4(sc->mem, EDU_IRQ_ACK, status);
	mtx_lock(&sc->mtx);
	sc->irq_status |= status;
	edu_interrupts++;
	wakeup(sc);
	mtx_unlock(&sc->mtx);
}

static int
edu_probe(device_t dev)
{

	if (pci_get_vendor(dev) != EDU_VENDOR ||
	    pci_get_device(dev) != EDU_DEVICE)
		return ENXIO;
	device_set_desc(dev, "QEMU edu device");
	return BUS_PROBE_DEFAULT;
}

static void
edu_check_registers(struct edu_softc *sc)
{
	uint32_t v;
	int n;

	v = bus_read_4(sc->mem, EDU_IDENT);
	if ((v & 0xff) != 0xed)
		FAIL("the identification register gives 0x%x\n", v);
	bus_write_4(sc->mem, EDU_LIVENESS, 0x12345678);
	v = bus_read_4(sc->mem, EDU_LIVENESS);
	if (v != ~0x12345678U)
		FAIL("the liveness register gives 0x%x\n", v);
	bus_write_4(sc->mem, EDU_FACTORIAL, 10);
	for (n = 0; n < 1000 && (bus_read_4(sc->mem, EDU_STATUS) & 1); n++)
		pause("edufac", 1);
	v = bus_read_4(sc->mem, EDU_FACTORIAL);
	if (v != 3628800)
		FAIL("the factorial of 10 is %u\n", v);
}

/* Wait until the interrupt handler sees a status bit of 'bits'. */
static int
edu_wait_irq(struct edu_softc *sc, uint32_t bits)
{
	int error = 0;

	mtx_assert(&sc->mtx, MA_OWNED);
	while ((sc->irq_status & bits) == 0 && error == 0)
		error = mtx_sleep(sc, &sc->mtx, 0, "eduirq", 5 * hz);
	return error;
}

static void
edu_check_interrupt(struct edu_softc *sc)
{
	int error;

	mtx_lock(&sc->mtx);
	sc->irq_status = 0;
	bus_write_4(sc->mem, EDU_IRQ_RAISE, EDU_IRQ_VALUE);
	error = edu_wait_irq(sc, ~0U);
	if (sc->irq_status != EDU_IRQ_VALUE)
		FAIL("the interrupt handler read the status 0x%x (sleep %d)\n",
		    sc->irq_status, error);
	mtx_unlock(&sc->mtx);
	if (bus_read_4(sc->mem, EDU_IRQ_STATUS) != 0)
		FAIL("the interrupt status is 0x%x after the acknowledgement\n",
		    bus_read_4(sc->mem, EDU_IRQ_STATUS));
}

struct edu_dma_seg {
	bus_addr_t	addr;
	int		nsegs;
	int		error;
};

static void
edu_dma_cb(void *arg, bus_dma_segment_t *segs, int nsegs, int error)
{
	struct edu_dma_seg *s = arg;

	s->nsegs = nsegs;
	s->error = error;
	if (error == 0 && nsegs > 0)
		s->addr = segs[0].ds_addr;
}

/* Copy EDU_DMA_LEN bytes between 'addr' and the buffer of the device. */
static int
edu_dma(struct edu_softc *sc, bus_addr_t addr, int to_ram)
{
	int error;

	mtx_lock(&sc->mtx);
	sc->irq_status = 0;
	bus_write_8(sc->mem, EDU_DMA_SRC, to_ram ? EDU_DMA_BUF : addr);
	bus_write_8(sc->mem, EDU_DMA_DST, to_ram ? addr : EDU_DMA_BUF);
	bus_write_8(sc->mem, EDU_DMA_COUNT, EDU_DMA_LEN);
	bus_write_8(sc->mem, EDU_DMA_CMD, EDU_DMA_START | EDU_DMA_IRQ |
	    (to_ram ? EDU_DMA_TO_RAM : 0));
	error = edu_wait_irq(sc, EDU_IRQ_DMA);
	mtx_unlock(&sc->mtx);
	if (error != 0)
		FAIL("no DMA interrupt (sleep %d, status 0x%x)\n", error,
		    sc->irq_status);
	return error;
}

static void
edu_fill(uint8_t *p, int seed)
{
	int i;

	for (i = 0; i < EDU_DMA_LEN; i++)
		p[i] = (uint8_t)(i * 7 + seed);
}

static int
edu_compare(const uint8_t *p, int seed)
{
	int i;

	for (i = 0; i < EDU_DMA_LEN; i++)
		if (p[i] != (uint8_t)(i * 7 + seed))
			return i;
	return -1;
}

static void
edu_check_dma(struct edu_softc *sc)
{
	bus_dma_tag_t tag, btag;
	bus_dmamap_t map, bmap;
	struct edu_dma_seg seg, bseg;
	uint8_t *va, *mbuf, *buf;
	int error, bad, i;

	error = bus_dma_tag_create(bus_get_dma_tag(sc->dev), 1, 0,
	    EDU_DMA_MASK, BUS_SPACE_MAXADDR, NULL, NULL, PAGE_SIZE, 1,
	    PAGE_SIZE, 0, NULL, NULL, &tag);
	if (error != 0) {
		FAIL("bus_dma_tag_create gives %d\n", error);
		return;
	}
	error = bus_dmamem_alloc(tag, (void **)&va, BUS_DMA_NOWAIT |
	    BUS_DMA_ZERO, &map);
	if (error != 0) {
		FAIL("bus_dmamem_alloc gives %d\n", error);
		bus_dma_tag_destroy(tag);
		return;
	}
	for (i = 0; i < PAGE_SIZE; i++)
		if (va[i] != 0) {
			FAIL("bus_dmamem_alloc with BUS_DMA_ZERO gives the "
			    "byte 0x%x at %d\n", va[i], i);
			break;
		}
	memset(&seg, 0, sizeof(seg));
	error = bus_dmamap_load(tag, map, va, EDU_DMA_LEN, edu_dma_cb, &seg,
	    BUS_DMA_NOWAIT);
	if (error != 0 || seg.error != 0 || seg.nsegs != 1) {
		FAIL("bus_dmamap_load gives %d (callback %d, %d segments)\n",
		    error, seg.error, seg.nsegs);
		goto out_mem;
	}
	if (seg.addr + EDU_DMA_LEN - 1 > EDU_DMA_MASK)
		FAIL("the DMA memory at 0x%lx is above the limit of the tag\n",
		    (u_long)seg.addr);

	/* From the memory to the device, and back. */
	edu_fill(va, 1);
	bus_dmamap_sync(tag, map, BUS_DMASYNC_PREWRITE);
	if (edu_dma(sc, seg.addr, 0) != 0)
		goto out_load;
	bus_dmamap_sync(tag, map, BUS_DMASYNC_POSTWRITE);
	memset(va, 0, EDU_DMA_LEN);
	bus_dmamap_sync(tag, map, BUS_DMASYNC_PREREAD);
	if (edu_dma(sc, seg.addr, 1) != 0)
		goto out_load;
	bus_dmamap_sync(tag, map, BUS_DMASYNC_POSTREAD);
	if ((bad = edu_compare(va, 1)) >= 0)
		FAIL("the DMA from the device gives other data at %d\n", bad);

	/*
	 * A buffer from malloc(9) at an offset of 8 bytes, and a tag that
	 * requires an alignment of a page: the map must bounce the buffer.
	 */
	error = bus_dma_tag_create(bus_get_dma_tag(sc->dev), PAGE_SIZE, 0,
	    EDU_DMA_MASK, BUS_SPACE_MAXADDR, NULL, NULL, EDU_DMA_LEN, 1,
	    EDU_DMA_LEN, 0, NULL, NULL, &btag);
	if (error != 0) {
		FAIL("bus_dma_tag_create (aligned) gives %d\n", error);
		goto out_load;
	}
	mbuf = malloc(EDU_DMA_LEN + 8, M_DEVBUF, M_WAITOK);
	buf = mbuf + 8;
	if ((error = bus_dmamap_create(btag, 0, &bmap)) != 0) {
		FAIL("bus_dmamap_create gives %d\n", error);
		goto out_btag;
	}
	memset(&bseg, 0, sizeof(bseg));
	error = bus_dmamap_load(btag, bmap, buf, EDU_DMA_LEN, edu_dma_cb,
	    &bseg, BUS_DMA_NOWAIT);
	if (error != 0 || bseg.error != 0 || bseg.nsegs != 1) {
		FAIL("bus_dmamap_load of the bounce buffer gives %d "
		    "(callback %d, %d segments)\n", error, bseg.error,
		    bseg.nsegs);
		goto out_bmap;
	}
	if ((bseg.addr & PAGE_MASK) != 0 ||
	    bseg.addr + EDU_DMA_LEN - 1 > EDU_DMA_MASK)
		FAIL("the bounce segment 0x%lx does not agree with the tag\n",
		    (u_long)bseg.addr);

	/* The bounce buffer to the device: PREWRITE copies the buffer. */
	edu_fill(buf, 2);
	bus_dmamap_sync(btag, bmap, BUS_DMASYNC_PREWRITE);
	if (edu_dma(sc, bseg.addr, 0) != 0)
		goto out_bload;
	bus_dmamap_sync(btag, bmap, BUS_DMASYNC_POSTWRITE);
	memset(va, 0, EDU_DMA_LEN);
	bus_dmamap_sync(tag, map, BUS_DMASYNC_PREREAD);
	if (edu_dma(sc, seg.addr, 1) != 0)
		goto out_bload;
	bus_dmamap_sync(tag, map, BUS_DMASYNC_POSTREAD);
	if ((bad = edu_compare(va, 2)) >= 0)
		FAIL("PREWRITE did not copy the buffer to the bounce "
		    "buffer (byte %d)\n", bad);

	/* The device to the bounce buffer: POSTREAD copies it back. */
	edu_fill(va, 3);
	bus_dmamap_sync(tag, map, BUS_DMASYNC_PREWRITE);
	if (edu_dma(sc, seg.addr, 0) != 0)
		goto out_bload;
	bus_dmamap_sync(tag, map, BUS_DMASYNC_POSTWRITE);
	memset(buf, 0, EDU_DMA_LEN);
	bus_dmamap_sync(btag, bmap, BUS_DMASYNC_PREREAD);
	if (edu_dma(sc, bseg.addr, 1) != 0)
		goto out_bload;
	bus_dmamap_sync(btag, bmap, BUS_DMASYNC_POSTREAD);
	if ((bad = edu_compare(buf, 3)) >= 0)
		FAIL("POSTREAD did not copy the bounce buffer to the "
		    "buffer (byte %d)\n", bad);

out_bload:
	bus_dmamap_unload(btag, bmap);
out_bmap:
	if ((error = bus_dmamap_destroy(btag, bmap)) != 0)
		FAIL("bus_dmamap_destroy gives %d\n", error);
out_btag:
	free(mbuf, M_DEVBUF);
	if ((error = bus_dma_tag_destroy(btag)) != 0)
		FAIL("bus_dma_tag_destroy (aligned) gives %d\n", error);
out_load:
	bus_dmamap_unload(tag, map);
out_mem:
	bus_dmamem_free(tag, va, map);
	if ((error = bus_dma_tag_destroy(tag)) != 0)
		FAIL("bus_dma_tag_destroy gives %d\n", error);
}

static void
edu_check_find(device_t dev)
{
	struct pci_map *pm;

	if (!is_pci_device(dev) || is_pci_device(device_get_parent(dev)))
		FAIL("is_pci_device is wrong\n");
	if (pci_find_bsf(pci_get_bus(dev), pci_get_slot(dev),
	    pci_get_function(dev)) != dev)
		FAIL("pci_find_bsf(%d, %d, %d) does not find the device\n",
		    pci_get_bus(dev), pci_get_slot(dev), pci_get_function(dev));
	if (pci_find_dbsf(0, pci_get_bus(dev), pci_get_slot(dev),
	    pci_get_function(dev) + 1) != NULL)
		FAIL("pci_find_dbsf finds a device that is not there\n");
	if (pci_find_class_from(0x00, 0xff, NULL) != dev ||
	    pci_find_class_from(0x00, 0xff, dev) != NULL)
		FAIL("pci_find_class_from is wrong\n");
	if (pci_find_base_class_from(0x00, NULL) != dev ||
	    pci_find_base_class_from(PCIC_DISPLAY, NULL) != NULL)
		FAIL("pci_find_base_class_from is wrong\n");
	pm = pci_find_bar(dev, PCIR_BAR(0));
	if (pm == NULL || !PCI_BAR_MEM(pm->pm_value) ||
	    pm->pm_size != edu_bar_size)
		FAIL("pci_find_bar of BAR 0 is wrong\n");
	if (pci_find_bar(dev, PCIR_BAR(5)) != NULL)
		FAIL("pci_find_bar finds a BAR that is not there\n");
}

/*
 * bus_dmamem_alloc(9) of 1 MB below the DMA limit of the device: the
 * limit of the memory is the limit of the tag, not a lower limit of VM.
 */
static void
edu_check_dma_1m(struct edu_softc *sc)
{
	bus_dma_tag_t tag;
	bus_dmamap_t map;
	uint8_t *va;
	vm_paddr_t pa0;
	int error;

	error = bus_dma_tag_create(bus_get_dma_tag(sc->dev), PAGE_SIZE, 0,
	    EDU_DMA_MASK, BUS_SPACE_MAXADDR, NULL, NULL, 1024 * 1024, 1,
	    1024 * 1024, 0, NULL, NULL, &tag);
	if (error != 0) {
		FAIL("bus_dma_tag_create (1 MB) gives %d\n", error);
		return;
	}
	error = bus_dmamem_alloc(tag, (void **)&va, BUS_DMA_NOWAIT |
	    BUS_DMA_ZERO, &map);
	if (error != 0) {
		FAIL("bus_dmamem_alloc of 1 MB below 0x%lx gives %d\n",
		    EDU_DMA_MASK, error);
	} else {
		pa0 = vtophys(va);
		if (vtophys(va + 1024 * 1024 - PAGE_SIZE) !=
		    pa0 + 1024 * 1024 - PAGE_SIZE ||
		    pa0 + 1024 * 1024 - 1 > EDU_DMA_MASK)
			FAIL("bus_dmamem_alloc of 1 MB: 0x%jx is not "
			    "contiguous or is above the limit\n",
			    (uintmax_t)pa0);
		bus_dmamem_free(tag, va, map);
	}
	bus_dma_tag_destroy(tag);
}

static void
edu_check_kmem(struct edu_softc *sc)
{
	static const size_t sizes[] = { 2000, 3 * PAGE_SIZE };
	vm_paddr_t pa, pa0;
	uint8_t *p;
	size_t i, off;
	int bad;

	/* malloc(9) memory has physical pages before the first access. */
	for (i = 0; i < nitems(sizes); i++) {
		p = malloc(sizes[i], M_DEVBUF, M_WAITOK);
		for (off = 0; off < sizes[i]; off += PAGE_SIZE)
			if (vtophys(p + off) == 0)
				FAIL("vtophys of byte %zu of a new malloc "
				    "block of %zu bytes gives 0\n", off,
				    sizes[i]);
		free(p, M_DEVBUF);
	}

	/* contigmalloc(9) below the DMA limit of the device. */
	p = contigmalloc(4 * PAGE_SIZE, M_DEVBUF, M_NOWAIT, 0, EDU_DMA_MASK,
	    PAGE_SIZE, 0);
	if (p == NULL) {
		FAIL("contigmalloc below 0x%lx fails\n", EDU_DMA_MASK);
		return;
	}
	pa0 = vtophys(p);
	for (off = PAGE_SIZE; off < 4 * PAGE_SIZE; off += PAGE_SIZE)
		if ((pa = vtophys(p + off)) != pa0 + off)
			FAIL("contigmalloc: page %zu is at 0x%jx, not 0x%jx\n",
			    off / PAGE_SIZE, (uintmax_t)pa,
			    (uintmax_t)(pa0 + off));
	if (pa0 + 4 * PAGE_SIZE - 1 > EDU_DMA_MASK)
		FAIL("contigmalloc: 0x%jx is above the limit\n",
		    (uintmax_t)pa0);
	/* The device reads the third page and writes the first page. */
	edu_fill(p + 2 * PAGE_SIZE, 4);
	memset(p, 0, EDU_DMA_LEN);
	if (edu_dma(sc, pa0 + 2 * PAGE_SIZE, 0) == 0 &&
	    edu_dma(sc, pa0, 1) == 0 && (bad = edu_compare(p, 4)) >= 0)
		FAIL("DMA with contigmalloc memory: byte %d\n", bad);
	free(p, M_DEVBUF);

	/*
	 * The limit of contigmalloc(9) is the DMA limit of the device, not a
	 * lower limit of VM: the first 16 MB of memory hold the boot image
	 * and do not have 1 MB of free contiguous memory.
	 */
	p = contigmalloc(1024 * 1024, M_DEVBUF, M_NOWAIT, 0, EDU_DMA_MASK,
	    PAGE_SIZE, 0);
	if (p == NULL) {
		FAIL("contigmalloc of 1 MB below 0x%lx fails\n",
		    EDU_DMA_MASK);
		return;
	}
	pa0 = vtophys(p);
	if (vtophys(p + 1024 * 1024 - PAGE_SIZE) !=
	    pa0 + 1024 * 1024 - PAGE_SIZE ||
	    pa0 + 1024 * 1024 - 1 > EDU_DMA_MASK)
		FAIL("contigmalloc of 1 MB: 0x%jx is not contiguous or is "
		    "above the limit\n", (uintmax_t)pa0);
	free(p, M_DEVBUF);

	/* The same for the DMA memory of bus_dma(9). */
	edu_check_dma_1m(sc);
}

static int
edu_attach(device_t dev)
{
	struct edu_softc *sc = device_get_softc(dev);
	uint32_t id;
	int error;

	sc->dev = dev;
	mtx_init(&sc->mtx, "edu", NULL, MTX_DEF);

	id = pci_read_config(dev, PCIR_DEVVENDOR, 4);
	if (id != ((uint32_t)EDU_DEVICE << 16 | EDU_VENDOR))
		FAIL("the configuration space gives the ID 0x%08x\n", id);
	/* QEMU gives the edu device the class code 0x00ff. */
	if (pci_get_class(dev) != 0x00 || pci_get_subclass(dev) != 0xff)
		FAIL("the class is 0x%02x%02x\n", pci_get_class(dev),
		    pci_get_subclass(dev));
	/* The edu device has an MSI capability. */
	if (pci_find_cap(dev, PCIY_MSI, NULL) != 0)
		FAIL("pci_find_cap does not find the MSI capability\n");
	if (pci_find_cap(dev, PCIY_EXPRESS, NULL) == 0)
		FAIL("pci_find_cap finds a capability that is not there\n");
	pci_enable_busmaster(dev);
	if (!(pci_read_config(dev, PCIR_COMMAND, 2) & PCIM_CMD_BUSMASTEREN))
		FAIL("pci_enable_busmaster does not set the bit\n");

	sc->mem_rid = PCIR_BAR(0);
	sc->mem = bus_alloc_resource_any(dev, SYS_RES_MEMORY, &sc->mem_rid,
	    RF_ACTIVE);
	if (sc->mem == NULL) {
		FAIL("bus_alloc_resource of BAR 0 gives NULL\n");
		return ENXIO;
	}
	edu_bar_phys = rman_get_start(sc->mem);
	edu_bar_size = rman_get_size(sc->mem);
	edu_check_registers(sc);
	edu_check_find(dev);

	sc->irq_rid = 0;
	sc->irq = bus_alloc_resource_any(dev, SYS_RES_IRQ, &sc->irq_rid,
	    RF_ACTIVE | RF_SHAREABLE);
	if (sc->irq == NULL) {
		FAIL("bus_alloc_resource of the IRQ gives NULL\n");
		return 0;
	}
	edu_irq = rman_get_start(sc->irq);
	error = bus_setup_intr(dev, sc->irq, INTR_TYPE_MISC | INTR_MPSAFE,
	    NULL, edu_intr, sc, &sc->intr);
	if (error != 0) {
		FAIL("bus_setup_intr gives %d\n", error);
		return 0;
	}
	edu_check_interrupt(sc);
	edu_check_dma(sc);
	edu_check_kmem(sc);
	edu_attached = 1;
	return 0;
}

static int
edu_detach(device_t dev)
{
	struct edu_softc *sc = device_get_softc(dev);
	int error;

	if (sc->intr != NULL &&
	    (error = bus_teardown_intr(dev, sc->irq, sc->intr)) != 0)
		FAIL("bus_teardown_intr gives %d\n", error);
	if (sc->irq != NULL)
		bus_release_resource(dev, SYS_RES_IRQ, sc->irq_rid, sc->irq);
	if (sc->mem != NULL)
		bus_release_resource(dev, SYS_RES_MEMORY, sc->mem_rid,
		    sc->mem);
	mtx_destroy(&sc->mtx);
	return 0;
}

/* Detach the driver: edu_main.c calls it at the end of the checks. */
void
edu_detach_all(void)
{
	devclass_t dc;
	device_t dev;

	if ((dc = devclass_find("edu")) == NULL ||
	    (dev = devclass_get_device(dc, 0)) == NULL) {
		FAIL("there is no edu device\n");
		return;
	}
	if (device_detach(dev) != 0)
		FAIL("device_detach gives an error\n");
}

static device_method_t edu_methods[] = {
	DEVMETHOD(device_probe,		edu_probe),
	DEVMETHOD(device_attach,	edu_attach),
	DEVMETHOD(device_detach,	edu_detach),
	DEVMETHOD_END
};

static driver_t edu_driver = {
	.name = "edu",
	.methods = edu_methods,
	.size = sizeof(struct edu_softc),
};

DRIVER_MODULE(edu, pci, edu_driver, NULL, NULL);
