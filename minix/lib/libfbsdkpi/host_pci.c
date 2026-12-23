/*
 * The host part of libfbsdkpi for devices: PCI through the PCI server,
 * physical memory through VM, and interrupts. This file uses the headers
 * of MINIX-CS and libsys. A program that uses these functions is a system
 * service: RS starts it, and its configuration gives its PCI devices.
 */
#include <minix/drivers.h>
#include <minix/vm.h>
#include <machine/pci.h>
#include <sys/mman.h>
#include <errno.h>

#include "fbsdkpi_host.h"

static void
host_pci_init(void)
{
	static int init_done;

	if (!init_done) {
		/*
		 * The drivers of the shim use the port instructions of x86
		 * (inb(), outb()) directly: bus_space(9) for the I/O BARs,
		 * and i915 for the VGA registers. The I/O privilege level
		 * (IOPL) of the process allows them, if the configuration of
		 * the service gives IOPENABLE; else the call fails and port
		 * access stops the process. The IOPL belongs to the process:
		 * each thread has it. IOPL allows all ports, but a PCI
		 * driver can already reach all memory with DMA.
		 */
		(void)sys_enable_iop(SELF);
		pci_init();
		/* A driver of a device gives physical addresses of pages. */
		fbsdkpi_service_pages_init();
		init_done = 1;
	}
}

int
fbsdkpi_host_pci_first(int *devind, unsigned int *vid, unsigned int *did)
{
	u16_t v, d;
	int r;

	host_pci_init();
	if ((r = pci_first_dev(devind, &v, &d)) == 0)
		return 0;
	*vid = v;
	*did = d;
	return r;
}

int
fbsdkpi_host_pci_next(int *devind, unsigned int *vid, unsigned int *did)
{
	u16_t v, d;
	int r;

	if ((r = pci_next_dev(devind, &v, &d)) == 0)
		return 0;
	*vid = v;
	*did = d;
	return r;
}

int
fbsdkpi_host_pci_find(int bus, int slot, int func, int *devind)
{

	unsigned int vid, did;
	int b, s, f, r;

	for (r = fbsdkpi_host_pci_first(devind, &vid, &did); r != 0;
	    r = fbsdkpi_host_pci_next(devind, &vid, &did)) {
		if (fbsdkpi_host_pci_slot(*devind, &b, &s, &f) == 0 &&
		    b == bus && s == slot && f == func)
			return 0;
	}
	return ENODEV;
}

int
fbsdkpi_host_pci_reserve(int devind)
{

	return pci_reserve_ok(devind) == OK ? 0 : EBUSY;
}

unsigned int
fbsdkpi_host_pci_read(int devind, int reg, int width)
{

	switch (width) {
	case 1:		return pci_attr_r8(devind, reg);
	case 2:		return pci_attr_r16(devind, reg);
	default:	return pci_attr_r32(devind, reg);
	}
}

int
fbsdkpi_host_pci_msi_count(int devind)
{

	return pci_find_cap(devind, CAP_T_MSI) != 0 ? 1 : 0;
}

int
fbsdkpi_host_pci_msi_enable(int devind, int *irq)
{
	int r;

	if ((r = pci_msi_enable(devind, irq)) != OK)
		return r < 0 ? -r : r;
	return 0;
}

void
fbsdkpi_host_pci_msi_reset(int devind)
{
	u16_t ctrl;
	int cap;

	if ((cap = pci_find_cap(devind, CAP_T_MSI)) == 0)
		return;
	ctrl = pci_attr_r16(devind, cap + CAP_MSI_CTRL);
	if ((ctrl & MSI_CTRL_EN) == 0)
		return;
	pci_attr_w16(devind, cap + CAP_MSI_CTRL, ctrl & ~MSI_CTRL_EN);
	pci_attr_w16(devind, PCI_CR,
	    pci_attr_r16(devind, PCI_CR) & ~PCI_CR_INTX_DIS);
}

void
fbsdkpi_host_pci_msi_disable(int devind, int irq)
{

	(void)pci_msi_disable(devind, irq);
}

void
fbsdkpi_host_pci_write(int devind, int reg, unsigned int val, int width)
{

	switch (width) {
	case 1:		pci_attr_w8(devind, reg, val); break;
	case 2:		pci_attr_w16(devind, reg, val); break;
	default:	pci_attr_w32(devind, reg, val); break;
	}
}

int
fbsdkpi_host_pci_bar(int devind, int reg, unsigned long long *base,
    unsigned long long *size, int *io)
{
	phys_bytes b, s;
	int ioflag;

	if (pci_get_bar(devind, reg, &b, &s, &ioflag) != OK)
		return ENOENT;
	*base = b;
	*size = s;
	*io = ioflag;
	return 0;
}

int
fbsdkpi_host_pci_slot(int devind, int *bus, int *slot, int *func)
{
	char *name;
	int domain;

	/* The PCI server gives "domain.bus.slot.function". */
	if ((name = pci_slot_name(devind)) == NULL ||
	    sscanf(name, "%d.%d.%d.%d", &domain, bus, slot, func) != 4)
		return EINVAL;
	return 0;
}

void *
fbsdkpi_host_map_phys_cache(unsigned long long base, unsigned long size,
    int cache)
{
	static const int modes[] = {
		[FBSDKPI_CACHE_WB] = MEMOBJ_CACHE_WB,
		[FBSDKPI_CACHE_WC] = MEMOBJ_CACHE_WC,
		[FBSDKPI_CACHE_UC] = MEMOBJ_CACHE_UC,
	};
	void *va;

	if (cache < 0 || cache >= (int)(sizeof(modes) / sizeof(modes[0])))
		return NULL;
	va = vm_map_phys_cache(SELF, (void *)(phys_bytes)base, size,
	    modes[cache]);
	return va == MAP_FAILED ? NULL : va;
}

void *
fbsdkpi_host_map_phys(unsigned long long base, unsigned long size)
{

	return fbsdkpi_host_map_phys_cache(base, size, FBSDKPI_CACHE_WB);
}

void
fbsdkpi_host_unmap_phys(void *va, unsigned long size)
{

	vm_unmap_phys(SELF, va, size);
}

int
fbsdkpi_host_self(void)
{
	char name[PROC_NAME_LEN];
	endpoint_t ep;
	int priv_flags, init_flags;

	if (sys_whoami(&ep, name, sizeof(name), &priv_flags,
	    &init_flags) != OK)
		return NONE;
	return ep;
}

int
fbsdkpi_host_notify(int ep)
{

	return ipc_notify(ep) == OK ? 0 : EINVAL;
}

/*
 * The kernel sends the notifications of an interrupt hook to the slot that
 * sets the policy. Thus the interrupt thread calls these functions.
 */
int
fbsdkpi_host_irq_attach(int irq, int *hook)
{
	int r;

	*hook = 0;
	if ((r = sys_irqsetpolicy(irq, 0, hook)) != OK)
		return r < 0 ? -r : EINVAL;
	if ((r = sys_irqenable(hook)) != OK) {
		sys_irqrmpolicy(hook);
		return r < 0 ? -r : EINVAL;
	}
	return 0;
}

int
fbsdkpi_host_irq_wait(void)
{
	message m;
	int status;

	for (;;) {
		if (ipc_receive(ANY, &m, &status) != OK)
			continue;
		if (!is_ipc_notify(status))
			continue;
		return m.m_source == HARDWARE;
	}
}

void
fbsdkpi_host_irq_enable(int hook)
{

	sys_irqenable(&hook);
}

void
fbsdkpi_host_irq_detach(int hook)
{

	sys_irqrmpolicy(&hook);
}

/*
 * DMA memory: alloc_contig() gives physically contiguous memory below
 * 4 GB, aligned to a page. Smaller limits use its flags for memory below
 * 16 MB or 1 MB. The caller checks the result against its limit.
 */
void *
fbsdkpi_host_dma_alloc(unsigned long size, unsigned long long lowaddr,
    unsigned long align, unsigned long long *pa)
{
	phys_bytes p;
	void *va;
	int flags = 0;

	if (align > 64 * 1024)
		return NULL;
	/*
	 * A limit between 16 MB and 4 GB (the DMA limit of a device): pages
	 * of VM below the limit (host_page.c). The first 16 MB have little
	 * free memory.
	 */
	if (lowaddr >= 0xffffffULL && lowaddr < 0xffffffffULL &&
	    fbsdkpi_host_contig_pages != NULL) {
		size = (size + 4095) & ~4095UL;
		if ((va = fbsdkpi_host_contig_pages(size, lowaddr,
		    align > 4096)) == NULL)
			return NULL;
		if (fbsdkpi_host_vtophys(va, 4096, pa) != 0) {
			munmap(va, size);
			return NULL;
		}
		return va;
	}
	if (align > 4096)
		flags |= AC_ALIGN64K;
	if (lowaddr < 0xfffffULL)
		flags |= AC_LOWER1M;
	else if (lowaddr < 0xffffffffULL)
		flags |= AC_LOWER16M;
	if ((va = alloc_contig(size, flags, &p)) == NULL)
		return NULL;
	*pa = p;
	return va;
}

void
fbsdkpi_host_dma_free(void *va, unsigned long size)
{

	free_contig(va, size);
}

int
fbsdkpi_host_vtophys(void *va, unsigned long len, unsigned long long *pa)
{
	struct vumap_vir vvec;
	struct vumap_phys pvec;
	int count = 1, r;

	vvec.vv_addr = (vir_bytes)va;
	vvec.vv_size = len;
	if ((r = sys_vumap(SELF, &vvec, 1, 0, VUA_READ | VUA_WRITE, &pvec,
	    &count)) != OK)
		return r < 0 ? -r : EFAULT;
	if (count != 1 || pvec.vp_size < len)
		return EFAULT;
	*pa = pvec.vp_addr;
	return 0;
}
