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
 * The ivars of a child are a struct pci_devinfo, as in FreeBSD: cfg has
 * the configuration that the PCI server gives, and the resource list has
 * an entry for each memory BAR (SYS_RES_MEMORY, rid PCIR_BAR(n)) and for
 * the IRQ line (SYS_RES_IRQ, rid 0). pci_reserve_map() reserves the range
 * of an entry in the rman of the bus; an allocation reserves the entry
 * first, thus LinuxKPI and FreeBSD drivers share the same resources. An
 * active memory resource maps the BAR into the process (bus space tag
 * X86_BUS_SPACE_MEM). I/O port BARs are not available.
 *
 * MSI: a device with an MSI capability can send its interrupts as one
 * message. pci_alloc_msi() gets an MSI IRQ from the kernel, programs the
 * capability and disables the INTx line (pci_msi_enable() of libsys), and
 * adds the IRQ to the resource list (SYS_RES_IRQ, rid 1), as FreeBSD does.
 * On some devices the INTx line stays quiet: Linux and FreeBSD use MSI
 * there (i915, and the I219 network controller of a NUC). When the shim
 * adds a device, it disables an MSI that a driver before it left enabled.
 * MSI-X is not available.
 *
 * Interrupts: bus_setup_intr() starts an interrupt thread for the handler.
 * The thread gets the notifications of the IRQ line from the kernel, runs
 * the filter and the handler, and enables the line again.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/bus.h>
#include <sys/interrupt.h>
#include <sys/kernel.h>
#include <sys/kthread.h>
#include <sys/lock.h>
#include <sys/malloc.h>
#include <sys/module.h>
#include <sys/pciio.h>
#include <sys/sysctl.h>
#include <sys/mutex.h>
#include <sys/proc.h>
#include <sys/rman.h>
#include <sys/sbuf.h>
#include <sys/sx.h>

#include <machine/bus.h>
#include <machine/md_var.h>
#include <machine/pci_cfgreg.h>
#include <machine/resource.h>

#include <dev/pci/pcireg.h>
#include <dev/pci/pcivar.h>
#include <dev/pci/pci_private.h>
#include <dev/pci/pcib_private.h>

#include "fbsdkpi.h"
#include "fbsdkpi_host.h"

/* The host bridge driver (hostb.c) and the vgapci driver (vgapci.c). */
extern driver_t *fbsdkpi_hostb_driver;
extern driver_t *fbsdkpi_vgapci_driver;

/* The sysctl node of the PCI bus: vga_pci.c adds its tunables to it. */
SYSCTL_NODE(_hw, OID_AUTO, pci, CTLFLAG_RD | CTLFLAG_MPSAFE, 0,
    "PCI bus tuning parameters");

/* The device of a child of the bus. The pci_devinfo is the first member:
 * the ivars of the child point to both. */
struct fbsdkpi_pci_dev {
	struct pci_devinfo dinfo;
	int		devind;		/* index in the PCI server */
	int		msi_irq;	/* the IRQ of the MSI, or 0 */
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
	int		busy;		/* the handlers run */
	struct mtx	mtx;
	LIST_ENTRY(fbsdkpi_intr) link;	/* in fbsdkpi_intrs */
};

/* The interrupt handlers, for _intr_drain(). */
static LIST_HEAD(, fbsdkpi_intr) fbsdkpi_intrs =
    LIST_HEAD_INITIALIZER(fbsdkpi_intrs);
static struct sx fbsdkpi_intrs_lock;
SX_SYSINIT(fbsdkpi_intrs, &fbsdkpi_intrs_lock, "fbsdkpi intrs");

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

/* A pci_map for each BAR that the PCI server gives, and a resource list
 * entry for each memory BAR. */
static void
add_bars(struct fbsdkpi_pci_dev *pd)
{
	pcicfgregs *cfg = &pd->dinfo.cfg;
	unsigned long long base, size;
	struct pci_map *pm;
	int io, reg;

	STAILQ_INIT(&cfg->maps);
	for (reg = PCIR_BAR(0); reg <= PCIR_BAR(5); reg += 4) {
		if (fbsdkpi_host_pci_bar(pd->devind, reg, &base, &size,
		    &io) != 0)
			continue;
		if (!io)
			resource_list_add(&pd->dinfo.resources, SYS_RES_MEMORY,
			    reg, base, base + size - 1, size);
		pm = malloc(sizeof(*pm), M_FBSDKPI_PCI, M_WAITOK | M_ZERO);
		pm->pm_reg = reg;
		pm->pm_size = size;
		pm->pm_value = fbsdkpi_host_pci_read(pd->devind, reg, 4);
		if (PCI_BAR_MEM(pm->pm_value) &&
		    (pm->pm_value & PCIM_BAR_MEM_TYPE) == PCIM_BAR_MEM_64)
			pm->pm_value |= (pci_addr_t)fbsdkpi_host_pci_read(
			    pd->devind, reg + 4, 4) << 32;
		STAILQ_INSERT_TAIL(&cfg->maps, pm, pm_link);
		cfg->nummaps++;
	}
}

static void
add_device(device_t dev, int devind, unsigned int vid, unsigned int did)
{
	struct fbsdkpi_pci_dev *pd;
	pcicfgregs *cfg;
	device_t child;
	int bus, slot, func;

	/*
	 * The service reserves its devices. A bridge stays free for other
	 * services: a driver reads only the configuration registers of a
	 * bridge (i915 reads those of the host bridge 0:0.0).
	 */
	if (fbsdkpi_host_pci_read(devind, PCIR_CLASS, 1) != PCIC_BRIDGE &&
	    fbsdkpi_host_pci_reserve(devind) != 0) {
		device_printf(dev, "device %04x:%04x is in use\n", vid, did);
		return;
	}
	/*
	 * A driver that ended with MSI enabled leaves the device without
	 * interrupts: the kernel released its MSI IRQ, and the INTx line is
	 * disabled. Linux also disables MSI when it finds a device
	 * (pci_msi_init()).
	 */
	if (fbsdkpi_host_pci_read(devind, PCIR_CLASS, 1) != PCIC_BRIDGE)
		fbsdkpi_host_pci_msi_reset(devind);
	pd = malloc(sizeof(*pd), M_FBSDKPI_PCI, M_WAITOK | M_ZERO);
	pd->devind = devind;
	resource_list_init(&pd->dinfo.resources);
	cfg = &pd->dinfo.cfg;
	cfg->vendor = vid;
	cfg->device = did;
	cfg->subvendor = fbsdkpi_host_pci_read(devind, PCIR_SUBVEND_0, 2);
	cfg->subdevice = fbsdkpi_host_pci_read(devind, PCIR_SUBDEV_0, 2);
	cfg->baseclass = fbsdkpi_host_pci_read(devind, PCIR_CLASS, 1);
	cfg->subclass = fbsdkpi_host_pci_read(devind, PCIR_SUBCLASS, 1);
	cfg->progif = fbsdkpi_host_pci_read(devind, PCIR_PROGIF, 1);
	cfg->revid = fbsdkpi_host_pci_read(devind, PCIR_REVID, 1);
	cfg->hdrtype = fbsdkpi_host_pci_read(devind, PCIR_HDRTYPE, 1) &
	    PCIM_HDRTYPE;
	cfg->intpin = fbsdkpi_host_pci_read(devind, PCIR_INTPIN, 1);
	/* The PCI server writes the IRQ line of the device here. */
	cfg->intline = fbsdkpi_host_pci_read(devind, PCIR_INTLINE, 1);
	if (fbsdkpi_host_pci_slot(devind, &bus, &slot, &func) == 0) {
		cfg->bus = bus;
		cfg->slot = slot;
		cfg->func = func;
	}
	add_bars(pd);
	if (cfg->intline != 0 && cfg->intline != PCI_INVALID_IRQ)
		resource_list_add(&pd->dinfo.resources, SYS_RES_IRQ, 0,
		    cfg->intline, cfg->intline, 1);

	child = device_add_child(dev, NULL, DEVICE_UNIT_ANY);
	cfg->dev = child;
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
	pcicfgregs *cfg = &pd->dinfo.cfg;

	switch (which) {
	case PCI_IVAR_SUBVENDOR:	*result = cfg->subvendor; break;
	case PCI_IVAR_SUBDEVICE:	*result = cfg->subdevice; break;
	case PCI_IVAR_VENDOR:		*result = cfg->vendor; break;
	case PCI_IVAR_DEVICE:		*result = cfg->device; break;
	case PCI_IVAR_DEVID:
		*result = (uint32_t)cfg->device << 16 | cfg->vendor;
		break;
	case PCI_IVAR_CLASS:		*result = cfg->baseclass; break;
	case PCI_IVAR_SUBCLASS:		*result = cfg->subclass; break;
	case PCI_IVAR_PROGIF:		*result = cfg->progif; break;
	case PCI_IVAR_REVID:		*result = cfg->revid; break;
	case PCI_IVAR_INTPIN:		*result = cfg->intpin; break;
	case PCI_IVAR_IRQ:		*result = cfg->intline; break;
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
	case PCI_IVAR_DOMAIN:		*result = cfg->domain; break;
	case PCI_IVAR_BUS:		*result = cfg->bus; break;
	case PCI_IVAR_SLOT:		*result = cfg->slot; break;
	case PCI_IVAR_FUNCTION:		*result = cfg->func; break;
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

static struct resource_list *
fbsdkpi_pci_get_resource_list(device_t dev, device_t child)
{

	return &pci_dev(child)->dinfo.resources;
}

/*
 * pci_reserve_map(): reserve the range of the resource list entry of a
 * child in the rman of the bus. The resource is not active. The range
 * comes from the PCI server: start, end, count and num have no effect.
 */
struct resource *
pci_reserve_map(device_t dev, device_t child, int type, int *rid,
    rman_res_t start __unused, rman_res_t end __unused,
    rman_res_t count __unused, u_int num __unused, u_int flags)
{
	struct fbsdkpi_pci_softc *sc = device_get_softc(dev);
	struct resource_list_entry *rle;
	struct resource *res;
	struct rman *rm;

	if (device_get_parent(child) != dev)
		return NULL;
	switch (type) {
	case SYS_RES_MEMORY:
		rm = &sc->mem_rman;
		break;
	case SYS_RES_IRQ:
		rm = &sc->irq_rman;
		flags |= RF_SHAREABLE;
		break;
	default:
		return NULL;
	}
	rle = resource_list_find(&pci_dev(child)->dinfo.resources, type, *rid);
	if (rle == NULL)
		return NULL;
	if (rle->res != NULL)
		return rle->res;
	res = rman_reserve_resource(rm, rle->start, rle->end, rle->count,
	    flags & ~RF_ACTIVE, child);
	if (res == NULL)
		return NULL;
	rman_set_rid(res, *rid);
	rman_set_type(res, type);
	rle->res = res;
	rle->flags |= RLE_RESERVED;
	return res;
}

/* An allocation reserves the entry first (pci_reserve_map()), then takes
 * it from the resource list. */
static struct resource *
fbsdkpi_pci_alloc_resource(device_t dev, device_t child, int type, int *rid,
    rman_res_t start, rman_res_t end, rman_res_t count, u_int flags)
{
	struct resource_list *rl;

	/* Only the children of the bus have resources of the bus. */
	if (device_get_parent(child) != dev)
		return NULL;
	if (pci_reserve_map(dev, child, type, rid, start, end, count, 1,
	    flags) == NULL)
		return NULL;
	rl = &pci_dev(child)->dinfo.resources;
	return resource_list_alloc(rl, dev, child, type, rid, start, end,
	    count, flags);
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

	return resource_list_release(&pci_dev(child)->dinfo.resources, dev,
	    child, r);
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
		ih->busy = run;
		mtx_unlock(&ih->mtx);
		if (!run)
			continue;
		if (ih->filter == NULL ||
		    (ih->filter(ih->arg) & FILTER_SCHEDULE_THREAD))
			if (ih->handler != NULL)
				ih->handler(ih->arg);
		mtx_lock(&ih->mtx);
		ih->busy = 0;
		wakeup(&ih->busy);
		mtx_unlock(&ih->mtx);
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
	sx_xlock(&fbsdkpi_intrs_lock);
	LIST_INSERT_HEAD(&fbsdkpi_intrs, ih, link);
	sx_xunlock(&fbsdkpi_intrs_lock);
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

	sx_xlock(&fbsdkpi_intrs_lock);
	LIST_REMOVE(ih, link);
	sx_xunlock(&fbsdkpi_intrs_lock);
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

/* Wait until the handlers of the IRQ that run now return. */
void
_intr_drain(int irq)
{
	struct fbsdkpi_intr *ih;

	sx_slock(&fbsdkpi_intrs_lock);
	LIST_FOREACH(ih, &fbsdkpi_intrs, link) {
		if (ih->irq != irq)
			continue;
		mtx_lock(&ih->mtx);
		while (ih->busy)
			mtx_sleep(&ih->busy, &ih->mtx, 0, "intrdr", 0);
		mtx_unlock(&ih->mtx);
	}
	sx_sunlock(&fbsdkpi_intrs_lock);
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
fbsdkpi_pci_msi_count(device_t dev, device_t child)
{

	return (fbsdkpi_host_pci_msi_count(pci_dev(child)->devind));
}

/* One message only: 'count' becomes 1. */
static int
fbsdkpi_pci_alloc_msi(device_t dev, device_t child, int *count)
{
	struct fbsdkpi_pci_dev *pd = pci_dev(child);
	int error, irq;

	if (*count < 1)
		return (EINVAL);
	if (pd->msi_irq != 0)
		return (ENXIO);
	if ((error = fbsdkpi_host_pci_msi_enable(pd->devind, &irq)) != 0)
		return (ENXIO);
	pd->msi_irq = irq;
	resource_list_add(&pd->dinfo.resources, SYS_RES_IRQ, 1, irq, irq, 1);
	*count = 1;
	return (0);
}

static int
fbsdkpi_pci_alloc_msix(device_t dev, device_t child, int *count)
{

	return (ENXIO);
}

static int
fbsdkpi_pci_release_msi(device_t dev, device_t child)
{
	struct fbsdkpi_pci_dev *pd = pci_dev(child);
	struct resource_list *rl = &pd->dinfo.resources;
	struct resource_list_entry *rle;

	if (pd->msi_irq == 0)
		return (ENODEV);
	if (resource_list_busy(rl, SYS_RES_IRQ, 1))
		return (EBUSY);
	/*
	 * An allocation reserves the entry in the rman of the bus
	 * (pci_reserve_map()), and the reservation stays after the release
	 * of the resource: free it here.
	 */
	rle = resource_list_find(rl, SYS_RES_IRQ, 1);
	if (rle != NULL && rle->res != NULL) {
		rman_release_resource(rle->res);
		rle->res = NULL;
		rle->flags &= ~RLE_RESERVED;
	}
	resource_list_delete(rl, SYS_RES_IRQ, 1);
	fbsdkpi_host_pci_msi_disable(pd->devind, pd->msi_irq);
	pd->msi_irq = 0;
	return (0);
}

/* The routing ID of a device: bus, slot and function. */
static int
fbsdkpi_pci_get_id(device_t dev, device_t child, enum pci_id_type type,
    uintptr_t *id)
{
	pcicfgregs *cfg = &pci_dev(child)->dinfo.cfg;

	if (type != PCI_ID_RID)
		return ENXIO;
	*id = PCI_RID(cfg->bus, cfg->slot, cfg->func);
	return 0;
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
	pcicfgregs *cfg = &pci_dev(child)->dinfo.cfg;

	sbuf_printf(sb, "vendor=0x%04x device=0x%04x subvendor=0x%04x "
	    "subdevice=0x%04x class=0x%02x%02x%02x", cfg->vendor, cfg->device,
	    cfg->subvendor, cfg->subdevice, cfg->baseclass, cfg->subclass,
	    cfg->progif);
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
	DEVMETHOD(bus_get_resource_list, fbsdkpi_pci_get_resource_list),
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
	DEVMETHOD(pci_alloc_msix,	fbsdkpi_pci_alloc_msix),
	DEVMETHOD(pci_msi_count,	fbsdkpi_pci_msi_count),
	DEVMETHOD(pci_release_msi,	fbsdkpi_pci_release_msi),
	DEVMETHOD(pci_get_id,		fbsdkpi_pci_get_id),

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

	/* The references put the drivers of hostb.c and vgapci.c in the
	 * program.
	 */
	if (fbsdkpi_hostb_driver == NULL || fbsdkpi_vgapci_driver == NULL)
		return (ENXIO);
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

/*
 * A PCI device is a child of the PCI bus, or a DRM device that LinuxKPI
 * attached to a vgapci device: such a device has the ivars of the PCI
 * device of its parent (linux_pci_attach_device()).
 */
bool
is_pci_device(device_t dev)
{
	device_t parent, bus;

	if (dev == NULL || (parent = device_get_parent(dev)) == NULL ||
	    (bus = pci_bus()) == NULL)
		return (false);
	if (parent == bus)
		return (true);
	return (device_get_parent(parent) == bus &&
	    device_get_ivars(dev) == device_get_ivars(parent));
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

struct pci_vd {
	uint16_t	vendor, device;
};

static bool
match_vd(device_t dev, const void *arg)
{
	const struct pci_vd *v = arg;

	return (pci_get_vendor(dev) == v->vendor &&
	    pci_get_device(dev) == v->device);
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
	STAILQ_FOREACH(pm, &pci_dev(dev)->dinfo.cfg.maps, pm_link)
		if (pm->pm_reg == reg)
			return (pm);
	return (NULL);
}

struct pci_map *
pci_first_bar(device_t dev)
{

	return (is_pci_device(dev) ? STAILQ_FIRST(&pci_dev(dev)->dinfo.cfg.maps) : NULL);
}

struct pci_map *
pci_next_bar(struct pci_map *pm)
{

	return (STAILQ_NEXT(pm, pm_link));
}

/* The default methods of the PCI bridge interface (pcib_if.m). */
int
pcib_maxfuncs(device_t dev __unused)
{

	return (PCI_FUNCMAX);
}

int
pcib_get_id(device_t pcib __unused, device_t dev, enum pci_id_type type,
    uintptr_t *id)
{

	if (type != PCI_ID_RID)
		return (ENXIO);
	*id = pci_get_rid(dev);
	return (0);
}

void
pcib_decode_rid(device_t pcib __unused, uint16_t rid, int *bus, int *slot,
    int *func)
{

	*bus = PCI_RID2BUS(rid);
	*slot = PCI_RID2SLOT(rid);
	*func = PCI_RID2FUNC(rid);
}

device_t
pci_find_device(uint16_t vendor, uint16_t device)
{
	struct pci_vd v = { vendor, device };

	return (pci_find_child(NULL, match_vd, &v));
}

/*
 * The configuration registers of a device by its address, as the early
 * configuration access of x86 gives them. The access goes to the PCI
 * server, thus it works before the PCI bus of the shim attaches
 * (fbsdkpi_pci_early()). The process reads only the devices of the PCI
 * server that it can use; for a different device the value is all ones,
 * as for an empty slot. MINIX-CS has one PCI domain.
 */
int
pci_cfgregopen(void)
{

	return (1);
}

u_int32_t
pci_cfgregread(int domain, int bus, int slot, int func, int reg, int bytes)
{
	int devind;

	if (domain != 0 ||
	    fbsdkpi_host_pci_find(bus, slot, func, &devind) != 0)
		return (bytes == 4 ? 0xffffffff : (1U << (8 * bytes)) - 1);
	return (fbsdkpi_host_pci_read(devind, reg, bytes));
}

void
pci_cfgregwrite(int domain, int bus, int slot, int func, int reg,
    u_int32_t data, int bytes)
{
	int devind;

	if (domain == 0 &&
	    fbsdkpi_host_pci_find(bus, slot, func, &devind) == 0)
		fbsdkpi_host_pci_write(devind, reg, data, bytes);
}

/*
 * FreeBSD runs the early PCI quirks of x86 at boot, before it loads
 * modules: the quirk of an Intel GPU finds its stolen memory, and
 * i915_init() (module_init()) reads the result.
 */
void
fbsdkpi_pci_early(void)
{

	pci_early_quirks();
}

/*
 * The configuration of the device for a suspend. MINIX-CS does not suspend
 * the computer, thus nothing is saved.
 */
void
pci_save_state(device_t dev __unused)
{
}
