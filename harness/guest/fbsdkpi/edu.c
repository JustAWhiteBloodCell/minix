/*
 * A FreeBSD driver for the "edu" PCI device of QEMU (vendor 0x1234, device
 * 0x11e8), compiled with the flags of the FreeBSD driver shim. edu_main.c
 * runs it as a system service. The driver checks the PCI bus of the shim:
 *   - probe and attach by vendor and device (pci_get_vendor/device),
 *   - the configuration space (pci_read_config) and a capability list,
 *   - a memory BAR as a bus_space resource: the identification, the
 *     liveness and the factorial registers of the device,
 *   - an interrupt: the device raises it (register 0x60), the handler runs
 *     in the interrupt thread, reads the status (0x24) and acknowledges it
 *     (0x64), and wakes the attach function,
 *   - bus_teardown_intr() and the release of the resources (detach).
 * The driver writes a "FAIL:" line for each failure.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/bus.h>
#include <sys/kernel.h>
#include <sys/lock.h>
#include <sys/module.h>
#include <sys/mutex.h>
#include <sys/rman.h>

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

static void
edu_check_interrupt(struct edu_softc *sc)
{
	int error;

	mtx_lock(&sc->mtx);
	sc->irq_status = 0;
	bus_write_4(sc->mem, EDU_IRQ_RAISE, EDU_IRQ_VALUE);
	error = 0;
	while (sc->irq_status == 0 && error == 0)
		error = mtx_sleep(sc, &sc->mtx, 0, "eduirq", 5 * hz);
	if (sc->irq_status != EDU_IRQ_VALUE)
		FAIL("the interrupt handler read the status 0x%x (sleep %d)\n",
		    sc->irq_status, error);
	mtx_unlock(&sc->mtx);
	if (bus_read_4(sc->mem, EDU_IRQ_STATUS) != 0)
		FAIL("the interrupt status is 0x%x after the acknowledgement\n",
		    bus_read_4(sc->mem, EDU_IRQ_STATUS));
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
