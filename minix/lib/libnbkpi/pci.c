/*
 * PCI of the NetBSD kernel programming interface, on the PCI server
 * (libsys pci_*), and the interrupts of PCI devices.
 */
#include <nbkpi.h>
#include <dev/pci/pcivar.h>

#include <minix/syslib.h>
#include <minix/vm.h>

#include "nbkpi_int.h"

/* The memory of DMA has no tag: all devices use alloc_contig(). */
static struct nbkpi_dma_tag {
	int	unused;
} dma_tag;

struct cfdriver pci_cd = { .cd_name = "pci" };

pcireg_t
pci_conf_read(pci_chipset_tag_t pc, pcitag_t tag, int reg)
{
	(void)pc;
	return pci_attr_r32(tag, reg);
}

void
pci_conf_write(pci_chipset_tag_t pc, pcitag_t tag, int reg, pcireg_t val)
{
	(void)pc;
	pci_attr_w32(tag, reg, val);
}

pcireg_t
pci_mapreg_type(pci_chipset_tag_t pc, pcitag_t tag, int reg)
{
	pcireg_t bar = pci_conf_read(pc, tag, reg);

	if (PCI_MAPREG_TYPE(bar) == PCI_MAPREG_TYPE_IO)
		return PCI_MAPREG_TYPE_IO;
	return PCI_MAPREG_TYPE_MEM | PCI_MAPREG_MEM_TYPE(bar);
}

/* Map a memory BAR into the process. The process has no I/O port BARs. */
int
pci_mapreg_map(const struct pci_attach_args *pa, int reg, pcireg_t type,
    int flags, bus_space_tag_t *tagp, bus_space_handle_t *handlep,
    bus_addr_t *basep, bus_size_t *sizep)
{
	phys_bytes base, size;
	int ioflag;
	void *va;

	(void)flags;
	if (PCI_MAPREG_TYPE(type) == PCI_MAPREG_TYPE_IO)
		return EINVAL;
	if (pci_get_bar(pa->pa_tag, reg, &base, &size, &ioflag) != OK ||
	    ioflag)
		return EINVAL;
	if ((va = vm_map_phys(SELF, (void *)base, size)) == MAP_FAILED)
		return ENOMEM;
	if (tagp != NULL)
		*tagp = 0;
	*handlep = (bus_space_handle_t)va;
	if (basep != NULL)
		*basep = base;
	if (sizep != NULL)
		*sizep = size;
	return 0;
}

void
bus_space_unmap(bus_space_tag_t tag, bus_space_handle_t handle,
    bus_size_t size)
{
	(void)tag;
	vm_unmap_phys(SELF, (void *)handle, size);
}

const struct device_compatible_entry *
pci_compatible_lookup(const struct pci_attach_args *pa,
    const struct device_compatible_entry *entries)
{
	const struct device_compatible_entry *e;

	for (e = entries; e->id != 0; e++)
		if (e->id == pa->pa_id)
			return e;
	return NULL;
}

int
pci_compatible_match(const struct pci_attach_args *pa,
    const struct device_compatible_entry *entries)
{
	return pci_compatible_lookup(pa, entries) != NULL;
}

/*
 * Interrupts: the process gets a notification from the kernel. The main
 * loop calls nbkpi_pci_intr(), which runs the handlers and enables the
 * interrupt again. The hook of an interrupt is its index in intrs[].
 */
static struct pci_intr {
	int		(*func)(void *);
	void		*arg;
	int		irq;
	int		hook;
	bool		used;
} intrs[4];

int
pci_intr_alloc(const struct pci_attach_args *pa, pci_intr_handle_t **ihps,
    int *counts, int maxtype)
{
	pci_intr_handle_t *ih;

	(void)counts; (void)maxtype;
	ih = kmem_alloc(sizeof(*ih), KM_SLEEP);
	*ih = pci_attr_r8(pa->pa_tag, PCI_INTERRUPT_REG);
	*ihps = ih;
	return 0;
}

void
pci_intr_release(pci_chipset_tag_t pc, pci_intr_handle_t *ihs, int count)
{
	(void)pc;
	kmem_free(ihs, count * sizeof(*ihs));
}

const char *
pci_intr_string(pci_chipset_tag_t pc, pci_intr_handle_t ih, char *buf,
    size_t len)
{
	(void)pc;
	snprintf(buf, len, "irq %d", ih);
	return buf;
}

void *
pci_intr_establish_xname(pci_chipset_tag_t pc, pci_intr_handle_t ih,
    int level, int (*func)(void *), void *arg, const char *xname)
{
	struct pci_intr *in;
	int r;

	(void)pc; (void)level;
	for (in = intrs; in < &intrs[__arraycount(intrs)]; in++)
		if (!in->used)
			break;
	if (in == &intrs[__arraycount(intrs)])
		return NULL;
	in->func = func;
	in->arg = arg;
	in->irq = ih;
	in->hook = in - intrs;
	if ((r = sys_irqsetpolicy(ih, 0, &in->hook)) != OK) {
		printf("%s: sys_irqsetpolicy(%d) failed: %d\n", xname, ih, r);
		return NULL;
	}
	if ((r = sys_irqenable(&in->hook)) != OK) {
		printf("%s: sys_irqenable(%d) failed: %d\n", xname, ih, r);
		sys_irqrmpolicy(&in->hook);
		return NULL;
	}
	in->used = true;
	return in;
}

void
pci_intr_disestablish(pci_chipset_tag_t pc, void *cookie)
{
	struct pci_intr *in = cookie;

	(void)pc;
	sys_irqrmpolicy(&in->hook);
	in->used = false;
}

void
nbkpi_pci_intr(void)
{
	struct pci_intr *in;

	for (in = intrs; in < &intrs[__arraycount(intrs)]; in++) {
		if (!in->used)
			continue;
		(void)in->func(in->arg);
		if (in->used)
			sys_irqenable(&in->hook);
	}
}

/* Attach the driver of the PCI function devind under "pci0". */
device_t
nbkpi_pci_attach(int devind)
{
	struct pci_attach_args pa;
	device_t root;

	root = config_attach_root(&pci_cd, NULL, 0);
	memset(&pa, 0, sizeof(pa));
	pa.pa_tag = devind;
	pa.pa_id = pci_conf_read(NULL, devind, PCI_ID_REG);
	pa.pa_class = pci_conf_read(NULL, devind, PCI_CLASS_REG);
	pa.pa_dmat = &dma_tag;
	pa.pa_dmat64 = &dma_tag;
	return config_found(root, &pa, NULL, CFARGS_NONE);
}
