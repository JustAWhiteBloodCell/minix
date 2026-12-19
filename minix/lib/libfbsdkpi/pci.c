/*
 * The PCI bus of libfbsdkpi: a newbus bus driver "pci" on the root bus. Its
 * children are the PCI devices that the PCI server gives to the service.
 * FreeBSD drivers attach to it with DRIVER_MODULE(name, pci, ...) and use
 * the PCI functions of dev/pci/pcivar.h (the methods of pci_if.m).
 *
 * The PCI server owns the configuration of the bus (the BARs and the IRQ
 * lines): this driver reads them from the PCI server and does not do the
 * work of dev/pci/pci.c of FreeBSD.
 *
 * The functions pci_find_bsf(), pci_find_dbsf(), pci_find_class_from()
 * and pci_find_base_class_from() find the children of the bus. The PCI
 * server does not give the bridges: pci_find_pcie_root_port() gives NULL.
 *
 * Resources: SYS_RES_MEMORY with the rid PCIR_BAR(n) maps a memory BAR
 * into the process (bus space tag X86_BUS_SPACE_MEM); SYS_RES_IRQ with
 * rid 0 is the IRQ line of the device. I/O port BARs and MSI are not
 * available.
 *
 * Interrupts: bus_setup_intr() starts an interrupt thread for the handler.
 * The thread gets the notifications of the IRQ line from the kernel, runs
 * the filter and the handler, and enables the line again.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/bus.h>
#include <sys/kernel.h>
#include <sys/kthread.h>
#include <sys/lock.h>
#include <sys/malloc.h>
#include <sys/module.h>
#include <sys/mutex.h>
#include <sys/proc.h>
#include <sys/rman.h>
#include <sys/sbuf.h>

#include <machine/bus.h>
#include <machine/resource.h>

#include <dev/pci/pcireg.h>
#include <dev/pci/pcivar.h>

#include "fbsdkpi.h"
#include "fbsdkpi_host.h"

/* The device of a child of the bus. */
struct fbsdkpi_pci_dev {
	int		devind;		/* index in the PCI server */
	uint16_t	vendor, device, subvendor, subdevice;
	uint8_t		class, subclass, progif, revid, intpin, irq;
	uint8_t		bus, slot, func;
	STAILQ_HEAD(, pci_map) maps;	/* the BARs */
};

struct fbsdkpi_pci_softc {
	struct rman	mem_rman;
	struct rman	irq_rman;
};

/* An interrupt handler and its thread. */
struct fbsdkpi_intr {
	driver_filter_t	*filter;
	driver_intr_t	*handler;
	void		*arg;
	int		irq;
	int		ep;		/* endpoint of the thread */
	int		state;		/* see below */
	int		error;		/* error of fbsdkpi_host_irq_attach() */
	struct mtx	mtx;
};

#define INTR_STARTING	0	/* the thread sets up the IRQ hook */
#define INTR_RUNNING	1	/* the thread waits for interrupts */
#define INTR_STOPPING	2	/* bus_teardown_intr() waits for the end */
#define INTR_DONE	3	/* the thread has ended */

static MALLOC_DEFINE(M_FBSDKPI_PCI, "fbsdkpi_pci", "PCI bus of libfbsdkpi");

static struct fbsdkpi_pci_dev *
pci_dev(device_t child)
{

	return device_get_ivars(child);
}

static void
fbsdkpi_pci_identify(driver_t *driver, device_t parent)
{

	if (device_find_child(parent, "pci", DEVICE_UNIT_ANY) == NULL)
		device_add_child(parent, "pci", DEVICE_UNIT_ANY);
}

static int
fbsdkpi_pci_probe(device_t dev)
{

	device_set_desc(dev, "PCI devices of the PCI server");
	return BUS_PROBE_GENERIC;
}

/* A pci_map for each BAR that the PCI server gives. */
static void
add_bars(struct fbsdkpi_pci_dev *pd)
{
	unsigned long long base, size;
	struct pci_map *pm;
	int io, reg;

	STAILQ_INIT(&pd->maps);
	for (reg = PCIR_BAR(0); reg <= PCIR_BAR(5); reg += 4) {
		if (fbsdkpi_host_pci_bar(pd->devind, reg, &base, &size,
		    &io) != 0)
			continue;
		pm = malloc(sizeof(*pm), M_FBSDKPI_PCI, M_WAITOK | M_ZERO);
		pm->pm_reg = reg;
		pm->pm_size = size;
		pm->pm_value = fbsdkpi_host_pci_read(pd->devind, reg, 4);
		if (PCI_BAR_MEM(pm->pm_value) &&
		    (pm->pm_value & PCIM_BAR_MEM_TYPE) == PCIM_BAR_MEM_64)
			pm->pm_value |= (pci_addr_t)fbsdkpi_host_pci_read(
			    pd->devind, reg + 4, 4) << 32;
		STAILQ_INSERT_TAIL(&pd->maps, pm, pm_link);
	}
}

static void
add_device(device_t dev, int devind, unsigned int vid, unsigned int did)
{
	struct fbsdkpi_pci_dev *pd;
	device_t child;
	int bus, slot, func;

	if (fbsdkpi_host_pci_reserve(devind) != 0) {
		device_printf(dev, "device %04x:%04x is in use\n", vid, did);
		return;
	}
	pd = malloc(sizeof(*pd), M_FBSDKPI_PCI, M_WAITOK | M_ZERO);
	pd->devind = devind;
	pd->vendor = vid;
	pd->device = did;
	pd->subvendor = fbsdkpi_host_pci_read(devind, PCIR_SUBVEND_0, 2);
	pd->subdevice = fbsdkpi_host_pci_read(devind, PCIR_SUBDEV_0, 2);
	pd->class = fbsdkpi_host_pci_read(devind, PCIR_CLASS, 1);
	pd->subclass = fbsdkpi_host_pci_read(devind, PCIR_SUBCLASS, 1);
	pd->progif = fbsdkpi_host_pci_read(devind, PCIR_PROGIF, 1);
	pd->revid = fbsdkpi_host_pci_read(devind, PCIR_REVID, 1);
	pd->intpin = fbsdkpi_host_pci_read(devind, PCIR_INTPIN, 1);
	/* The PCI server writes the IRQ line of the device here. */
	pd->irq = fbsdkpi_host_pci_read(devind, PCIR_INTLINE, 1);
	if (fbsdkpi_host_pci_slot(devind, &bus, &slot, &func) == 0) {
		pd->bus = bus;
		pd->slot = slot;
		pd->func = func;
	}
	add_bars(pd);

	child = device_add_child(dev, NULL, DEVICE_UNIT_ANY);
	device_set_ivars(child, pd);
}

static int
fbsdkpi_pci_attach(device_t dev)
{
	struct fbsdkpi_pci_softc *sc = device_get_softc(dev);
	unsigned int vid, did;
	int devind, r;

	sc->mem_rman.rm_type = RMAN_ARRAY;
	sc->mem_rman.rm_descr = "PCI memory";
	sc->irq_rman.rm_type = RMAN_ARRAY;
	sc->irq_rman.rm_descr = "PCI interrupts";
	if (rman_init(&sc->mem_rman) != 0 ||
	    rman_manage_region(&sc->mem_rman, 0, ~0) != 0 ||
	    rman_init(&sc->irq_rman) != 0 ||
	    rman_manage_region(&sc->irq_rman, 0, ~0) != 0)
		panic("fbsdkpi_pci_attach: rman");

	for (r = fbsdkpi_host_pci_first(&devind, &vid, &did); r != 0;
	    r = fbsdkpi_host_pci_next(&devind, &vid, &did))
		add_device(dev, devind, vid, did);

	bus_attach_children(dev);
	return 0;
}

static int
fbsdkpi_pci_read_ivar(device_t dev, device_t child, int which,
    uintptr_t *result)
{
	struct fbsdkpi_pci_dev *pd = pci_dev(child);

	switch (which) {
	case PCI_IVAR_SUBVENDOR:	*result = pd->subvendor; break;
	case PCI_IVAR_SUBDEVICE:	*result = pd->subdevice; break;
	case PCI_IVAR_VENDOR:		*result = pd->vendor; break;
	case PCI_IVAR_DEVICE:		*result = pd->device; break;
	case PCI_IVAR_DEVID:
		*result = (uint32_t)pd->device << 16 | pd->vendor;
		break;
	case PCI_IVAR_CLASS:		*result = pd->class; break;
	case PCI_IVAR_SUBCLASS:		*result = pd->subclass; break;
	case PCI_IVAR_PROGIF:		*result = pd->progif; break;
	case PCI_IVAR_REVID:		*result = pd->revid; break;
	case PCI_IVAR_INTPIN:		*result = pd->intpin; break;
	case PCI_IVAR_IRQ:		*result = pd->irq; break;
	case PCI_IVAR_CMDREG:
		*result = fbsdkpi_host_pci_read(pd->devind, PCIR_COMMAND, 2);
		break;
	case PCI_IVAR_CACHELNSZ:
		*result = fbsdkpi_host_pci_read(pd->devind, PCIR_CACHELNSZ, 1);
		break;
	case PCI_IVAR_LATTIMER:
		*result = fbsdkpi_host_pci_read(pd->devind, PCIR_LATTIMER, 1);
		break;
	case PCI_IVAR_MINGNT:
		*result = fbsdkpi_host_pci_read(pd->devind, PCIR_MINGNT, 1);
		break;
	case PCI_IVAR_MAXLAT:
		*result = fbsdkpi_host_pci_read(pd->devind, PCIR_MAXLAT, 1);
		break;
	case PCI_IVAR_DOMAIN:
		*result = 0;
		break;
	case PCI_IVAR_BUS:		*result = pd->bus; break;
	case PCI_IVAR_SLOT:		*result = pd->slot; break;
	case PCI_IVAR_FUNCTION:		*result = pd->func; break;
	default:
		return ENOENT;
	}
	return 0;
}

static int
fbsdkpi_pci_write_ivar(device_t dev, device_t child, int which,
    uintptr_t value)
{

	return EINVAL;
}

static struct resource *
fbsdkpi_pci_alloc_resource(device_t dev, device_t child, int type, int *rid,
    rman_res_t start, rman_res_t end, rman_res_t count, u_int flags)
{
	struct fbsdkpi_pci_softc *sc = device_get_softc(dev);
	struct fbsdkpi_pci_dev *pd;
	unsigned long long base, size;
	struct resource *res;
	struct rman *rm;
	int io;

	/* Only the children of the bus have resources of the bus. */
	if (device_get_parent(child) != dev)
		return NULL;
	pd = pci_dev(child);

	switch (type) {
	case SYS_RES_MEMORY:
		if (*rid < PCIR_BAR(0) || *rid > PCIR_BAR(PCIR_MAX_BAR_0) ||
		    fbsdkpi_host_pci_bar(pd->devind, *rid, &base, &size,
		    &io) != 0 || io)
			return NULL;
		start = base;
		end = base + size - 1;
		count = size;
		rm = &sc->mem_rman;
		break;
	case SYS_RES_IRQ:
		if (*rid != 0 || pd->irq == 0 || pd->irq == 0xff)
			return NULL;
		start = end = pd->irq;
		count = 1;
		flags |= RF_SHAREABLE;
		rm = &sc->irq_rman;
		break;
	default:
		return NULL;
	}

	res = rman_reserve_resource(rm, start, end, count, flags & ~RF_ACTIVE,
	    child);
	if (res == NULL)
		return NULL;
	rman_set_rid(res, *rid);
	rman_set_type(res, type);
	if ((flags & RF_ACTIVE) &&
	    bus_activate_resource(child, res) != 0) {
		rman_release_resource(res);
		return NULL;
	}
	return res;
}

static int
fbsdkpi_pci_activate_resource(device_t dev, device_t child,
    struct resource *r)
{
	void *va;

	if (rman_get_type(r) == SYS_RES_MEMORY) {
		va = fbsdkpi_host_map_phys(rman_get_start(r), rman_get_size(r));
		if (va == NULL)
			return ENOMEM;
		rman_set_virtual(r, va);
		rman_set_bustag(r, X86_BUS_SPACE_MEM);
		rman_set_bushandle(r, (bus_space_handle_t)va);
	}
	return rman_activate_resource(r);
}

static int
fbsdkpi_pci_deactivate_resource(device_t dev, device_t child,
    struct resource *r)
{
	int error;

	if ((error = rman_deactivate_resource(r)) != 0)
		return error;
	if (rman_get_type(r) == SYS_RES_MEMORY &&
	    rman_get_virtual(r) != NULL) {
		fbsdkpi_host_unmap_phys(rman_get_virtual(r), rman_get_size(r));
		rman_set_virtual(r, NULL);
	}
	return 0;
}

static int
fbsdkpi_pci_release_resource(device_t dev, device_t child,
    struct resource *r)
{
	int error;

	if (rman_get_flags(r) & RF_ACTIVE) {
		error = bus_deactivate_resource(child, r);
		if (error != 0)
			return error;
	}
	return rman_release_resource(r);
}

/*
 * The interrupt thread. The kernel sends the notifications of the IRQ hook
 * to the thread that sets the policy, thus the thread attaches the hook
 * itself.
 */
static void __dead2
intr_thread(void *arg)
{
	struct fbsdkpi_intr *ih = arg;
	int hook, error, run;

	error = fbsdkpi_host_irq_attach(ih->irq, &hook);
	mtx_lock(&ih->mtx);
	ih->ep = fbsdkpi_host_self();
	ih->error = error;
	ih->state = error != 0 ? INTR_DONE : INTR_RUNNING;
	wakeup(ih);
	mtx_unlock(&ih->mtx);
	if (error != 0)
		kthread_exit();

	for (;;) {
		run = fbsdkpi_host_irq_wait();
		mtx_lock(&ih->mtx);
		if (ih->state == INTR_STOPPING) {
			mtx_unlock(&ih->mtx);
			break;
		}
		mtx_unlock(&ih->mtx);
		if (!run)
			continue;
		if (ih->filter == NULL ||
		    (ih->filter(ih->arg) & FILTER_SCHEDULE_THREAD))
			if (ih->handler != NULL)
				ih->handler(ih->arg);
		fbsdkpi_host_irq_enable(hook);
	}

	fbsdkpi_host_irq_detach(hook);
	mtx_lock(&ih->mtx);
	ih->state = INTR_DONE;
	wakeup(ih);
	mtx_unlock(&ih->mtx);
	kthread_exit();
}

static int
fbsdkpi_pci_setup_intr(device_t dev, device_t child, struct resource *irq,
    int flags, driver_filter_t *filter, driver_intr_t *handler, void *arg,
    void **cookiep)
{
	struct fbsdkpi_intr *ih;
	int error;

	if (rman_get_type(irq) != SYS_RES_IRQ ||
	    (filter == NULL && handler == NULL))
		return EINVAL;

	ih = malloc(sizeof(*ih), M_FBSDKPI_PCI, M_WAITOK | M_ZERO);
	ih->filter = filter;
	ih->handler = handler;
	ih->arg = arg;
	ih->irq = rman_get_start(irq);
	ih->state = INTR_STARTING;
	mtx_init(&ih->mtx, "fbsdkpi intr", NULL, MTX_DEF);

	error = kthread_add(intr_thread, ih, NULL, NULL, 0, 0, "irq%d: %s",
	    ih->irq, device_get_nameunit(child));
	if (error != 0)
		goto fail;
	mtx_lock(&ih->mtx);
	while (ih->state == INTR_STARTING)
		mtx_sleep(ih, &ih->mtx, 0, "intrst", 0);
	error = ih->error;
	mtx_unlock(&ih->mtx);
	if (error != 0)
		goto fail;
	*cookiep = ih;
	return 0;

fail:
	mtx_destroy(&ih->mtx);
	free(ih, M_FBSDKPI_PCI);
	return error;
}

static int
fbsdkpi_pci_teardown_intr(device_t dev, device_t child, struct resource *irq,
    void *cookie)
{
	struct fbsdkpi_intr *ih = cookie;

	mtx_lock(&ih->mtx);
	ih->state = INTR_STOPPING;
	mtx_unlock(&ih->mtx);
	fbsdkpi_host_notify(ih->ep);
	mtx_lock(&ih->mtx);
	while (ih->state != INTR_DONE)
		mtx_sleep(ih, &ih->mtx, 0, "intrtd", 0);
	mtx_unlock(&ih->mtx);
	mtx_destroy(&ih->mtx);
	free(ih, M_FBSDKPI_PCI);
	return 0;
}

static uint32_t
fbsdkpi_pci_read_config(device_t dev, device_t child, int reg, int width)
{

	return fbsdkpi_host_pci_read(pci_dev(child)->devind, reg, width);
}

static void
fbsdkpi_pci_write_config(device_t dev, device_t child, int reg,
    uint32_t val, int width)
{

	fbsdkpi_host_pci_write(pci_dev(child)->devind, reg, val, width);
}

static int
set_command_bits(device_t child, uint16_t set, uint16_t clear)
{
	int devind = pci_dev(child)->devind;
	uint16_t cmd;

	cmd = fbsdkpi_host_pci_read(devind, PCIR_COMMAND, 2);
	cmd = (cmd | set) & ~clear;
	fbsdkpi_host_pci_write(devind, PCIR_COMMAND, cmd, 2);
	return 0;
}

static int
fbsdkpi_pci_enable_busmaster(device_t dev, device_t child)
{

	return set_command_bits(child, PCIM_CMD_BUSMASTEREN, 0);
}

static int
fbsdkpi_pci_disable_busmaster(device_t dev, device_t child)
{

	return set_command_bits(child, 0, PCIM_CMD_BUSMASTEREN);
}

static int
fbsdkpi_pci_enable_io(device_t dev, device_t child, int space)
{

	return set_command_bits(child, space == SYS_RES_MEMORY ?
	    PCIM_CMD_MEMEN : PCIM_CMD_PORTEN, 0);
}

static int
fbsdkpi_pci_disable_io(device_t dev, device_t child, int space)
{

	return set_command_bits(child, 0, space == SYS_RES_MEMORY ?
	    PCIM_CMD_MEMEN : PCIM_CMD_PORTEN);
}

static int
fbsdkpi_pci_get_powerstate(device_t dev, device_t child)
{

	return PCI_POWERSTATE_D0;
}

static int
fbsdkpi_pci_set_powerstate(device_t dev, device_t child, int state)
{

	return state == PCI_POWERSTATE_D0 ? 0 : EOPNOTSUPP;
}

/* The capability list of the configuration space, after 'start'. */
static int
fbsdkpi_pci_find_next_cap(device_t dev, device_t child, int capability,
    int start, int *capreg)
{
	int devind = pci_dev(child)->devind;
	int ptr, n;

	if (start == 0) {
		if (!(fbsdkpi_host_pci_read(devind, PCIR_STATUS, 2) &
		    PCIM_STATUS_CAPPRESENT))
			return ENXIO;
		ptr = fbsdkpi_host_pci_read(devind, PCIR_CAP_PTR, 1);
	} else
		ptr = fbsdkpi_host_pci_read(devind, start + PCICAP_NEXTPTR, 1);

	/* A list with a loop ends after 48 entries. */
	for (n = 0; ptr != 0 && n < 48; n++) {
		if ((int)fbsdkpi_host_pci_read(devind, ptr + PCICAP_ID, 1) ==
		    capability) {
			if (capreg != NULL)
				*capreg = ptr;
			return 0;
		}
		ptr = fbsdkpi_host_pci_read(devind, ptr + PCICAP_NEXTPTR, 1);
	}
	return ENOENT;
}

static int
fbsdkpi_pci_find_cap(device_t dev, device_t child, int capability,
    int *capreg)
{

	return fbsdkpi_pci_find_next_cap(dev, child, capability, 0, capreg);
}

/* The extended capabilities are not available. */
static int
fbsdkpi_pci_find_extcap(device_t dev, device_t child, int capability,
    int *capreg)
{

	return ENOENT;
}

static int
fbsdkpi_pci_find_next_extcap(device_t dev, device_t child, int capability,
    int start, int *capreg)
{

	return ENOENT;
}

static int
fbsdkpi_pci_find_htcap(device_t dev, device_t child, int capability,
    int *capreg)
{

	return ENOENT;
}

static int
fbsdkpi_pci_find_next_htcap(device_t dev, device_t child, int capability,
    int start, int *capreg)
{

	return ENOENT;
}

static int
fbsdkpi_pci_alloc_msi(device_t dev, device_t child, int *count)
{

	return ENXIO;
}

static int
fbsdkpi_pci_release_msi(device_t dev, device_t child)
{

	return ENODEV;
}

static int
fbsdkpi_pci_child_location(device_t dev, device_t child, struct sbuf *sb)
{

	sbuf_printf(sb, "devind=%d", pci_dev(child)->devind);
	return 0;
}

static int
fbsdkpi_pci_child_pnpinfo(device_t dev, device_t child, struct sbuf *sb)
{
	struct fbsdkpi_pci_dev *pd = pci_dev(child);

	sbuf_printf(sb, "vendor=0x%04x device=0x%04x subvendor=0x%04x "
	    "subdevice=0x%04x class=0x%02x%02x%02x", pd->vendor, pd->device,
	    pd->subvendor, pd->subdevice, pd->class, pd->subclass, pd->progif);
	return 0;
}

static device_method_t fbsdkpi_pci_methods[] = {
	DEVMETHOD(device_identify,	fbsdkpi_pci_identify),
	DEVMETHOD(device_probe,		fbsdkpi_pci_probe),
	DEVMETHOD(device_attach,	fbsdkpi_pci_attach),
	DEVMETHOD(device_detach,	bus_generic_detach),
	DEVMETHOD(device_shutdown,	bus_generic_shutdown),
	DEVMETHOD(device_suspend,	bus_generic_suspend),
	DEVMETHOD(device_resume,	bus_generic_resume),

	DEVMETHOD(bus_print_child,	bus_generic_print_child),
	DEVMETHOD(bus_read_ivar,	fbsdkpi_pci_read_ivar),
	DEVMETHOD(bus_write_ivar,	fbsdkpi_pci_write_ivar),
	DEVMETHOD(bus_alloc_resource,	fbsdkpi_pci_alloc_resource),
	DEVMETHOD(bus_release_resource,	fbsdkpi_pci_release_resource),
	DEVMETHOD(bus_activate_resource, fbsdkpi_pci_activate_resource),
	DEVMETHOD(bus_deactivate_resource, fbsdkpi_pci_deactivate_resource),
	DEVMETHOD(bus_setup_intr,	fbsdkpi_pci_setup_intr),
	DEVMETHOD(bus_teardown_intr,	fbsdkpi_pci_teardown_intr),
	DEVMETHOD(bus_child_location,	fbsdkpi_pci_child_location),
	DEVMETHOD(bus_child_pnpinfo,	fbsdkpi_pci_child_pnpinfo),

	DEVMETHOD(pci_read_config,	fbsdkpi_pci_read_config),
	DEVMETHOD(pci_write_config,	fbsdkpi_pci_write_config),
	DEVMETHOD(pci_enable_busmaster,	fbsdkpi_pci_enable_busmaster),
	DEVMETHOD(pci_disable_busmaster, fbsdkpi_pci_disable_busmaster),
	DEVMETHOD(pci_enable_io,	fbsdkpi_pci_enable_io),
	DEVMETHOD(pci_disable_io,	fbsdkpi_pci_disable_io),
	DEVMETHOD(pci_get_powerstate,	fbsdkpi_pci_get_powerstate),
	DEVMETHOD(pci_set_powerstate,	fbsdkpi_pci_set_powerstate),
	DEVMETHOD(pci_find_cap,		fbsdkpi_pci_find_cap),
	DEVMETHOD(pci_find_next_cap,	fbsdkpi_pci_find_next_cap),
	DEVMETHOD(pci_find_extcap,	fbsdkpi_pci_find_extcap),
	DEVMETHOD(pci_find_next_extcap,	fbsdkpi_pci_find_next_extcap),
	DEVMETHOD(pci_find_htcap,	fbsdkpi_pci_find_htcap),
	DEVMETHOD(pci_find_next_htcap,	fbsdkpi_pci_find_next_htcap),
	DEVMETHOD(pci_alloc_msi,	fbsdkpi_pci_alloc_msi),
	DEVMETHOD(pci_alloc_msix,	fbsdkpi_pci_alloc_msi),
	DEVMETHOD(pci_release_msi,	fbsdkpi_pci_release_msi),

	DEVMETHOD_END
};

static driver_t fbsdkpi_pci_driver = {
	.name = "pci",
	.methods = fbsdkpi_pci_methods,
	.size = sizeof(struct fbsdkpi_pci_softc),
};

DRIVER_MODULE(fbsdkpi_pci, root, fbsdkpi_pci_driver, NULL, NULL);
MODULE_VERSION(pci, 1);

/*
 * Attach the PCI bus and the drivers of its devices. A driver host calls
 * this function after fbsdkpi_init(); the call also links this file into
 * the program. Newbus probes the drivers of a pass only when the current
 * pass is at that pass or later: root_bus_configure() sets the default
 * pass, and attaches the children of the root bus.
 */
int
fbsdkpi_pci_init(void)
{

	if (bus_get_pass() < BUS_PASS_DEFAULT)
		root_bus_configure();
	else {
		bus_identify_children(root_bus);
		bus_attach_children(root_bus);
	}
	return device_find_child(root_bus, "pci", DEVICE_UNIT_ANY) != NULL ?
	    0 : ENXIO;
}

/* The PCI bus of the shim (the device "pci0"), or NULL. */
static device_t
pci_bus(void)
{
	devclass_t dc;

	if ((dc = devclass_find("pci")) == NULL)
		return (NULL);
	return (devclass_get_device(dc, 0));
}

bool
is_pci_device(device_t dev)
{
	device_t parent;

	return (dev != NULL && (parent = device_get_parent(dev)) != NULL &&
	    parent == pci_bus());
}

/*
 * Find the first child after 'from' (or the first child if 'from' is NULL)
 * for which match() is true.
 */
static device_t
pci_find_child(device_t from, bool (*match)(device_t, const void *),
    const void *arg)
{
	device_t bus, *children, found = NULL;
	int i, n;

	if ((bus = pci_bus()) == NULL ||
	    device_get_children(bus, &children, &n) != 0)
		return (NULL);
	i = 0;
	if (from != NULL) {
		while (i < n && children[i] != from)
			i++;
		i++;
	}
	for (; i < n; i++)
		if (match(children[i], arg)) {
			found = children[i];
			break;
		}
	free(children, M_TEMP);
	return (found);
}

struct pci_bsf {
	uint32_t	domain;
	uint8_t		bus, slot, func;
};

static bool
match_bsf(device_t dev, const void *arg)
{
	const struct pci_bsf *b = arg;

	return (pci_get_domain(dev) == b->domain && pci_get_bus(dev) == b->bus &&
	    pci_get_slot(dev) == b->slot && pci_get_function(dev) == b->func);
}

device_t
pci_find_dbsf(uint32_t domain, uint8_t bus, uint8_t slot, uint8_t func)
{
	struct pci_bsf b = { domain, bus, slot, func };

	return (pci_find_child(NULL, match_bsf, &b));
}

device_t
pci_find_bsf(uint8_t bus, uint8_t slot, uint8_t func)
{

	return (pci_find_dbsf(0, bus, slot, func));
}

struct pci_class {
	int	class, subclass;	/* subclass -1: any */
};

static bool
match_class(device_t dev, const void *arg)
{
	const struct pci_class *c = arg;

	return (pci_get_class(dev) == c->class &&
	    (c->subclass < 0 || pci_get_subclass(dev) == c->subclass));
}

device_t
pci_find_class_from(uint8_t class, uint8_t subclass, device_t from)
{
	struct pci_class c = { class, subclass };

	return (pci_find_child(from, match_class, &c));
}

device_t
pci_find_class(uint8_t class, uint8_t subclass)
{

	return (pci_find_class_from(class, subclass, NULL));
}

device_t
pci_find_base_class_from(uint8_t class, device_t from)
{
	struct pci_class c = { class, -1 };

	return (pci_find_child(from, match_class, &c));
}

device_t
pci_find_pcie_root_port(device_t dev __unused)
{

	return (NULL);
}

struct pci_map *
pci_find_bar(device_t dev, int reg)
{
	struct pci_map *pm;

	if (!is_pci_device(dev))
		return (NULL);
	STAILQ_FOREACH(pm, &pci_dev(dev)->maps, pm_link)
		if (pm->pm_reg == reg)
			return (pm);
	return (NULL);
}

struct pci_map *
pci_first_bar(device_t dev)
{

	return (is_pci_device(dev) ? STAILQ_FIRST(&pci_dev(dev)->maps) : NULL);
}

struct pci_map *
pci_next_bar(struct pci_map *pm)
{

	return (STAILQ_NEXT(pm, pm_link));
}
