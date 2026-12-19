/*
 * The host part of libfbsdkpi for devices: PCI through the PCI server,
 * physical memory through VM, and interrupts. This file uses the headers
 * of MINIX-CS and libsys. A program that uses these functions is a system
 * service: RS starts it, and its configuration gives its PCI devices.
 */
#include <minix/drivers.h>
#include <minix/vm.h>
#include <sys/mman.h>
#include <errno.h>

#include "fbsdkpi_host.h"

int
fbsdkpi_host_pci_first(int *devind, unsigned int *vid, unsigned int *did)
{
	static int init_done;
	u16_t v, d;
	int r;

	if (!init_done) {
		pci_init();
		init_done = 1;
	}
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

void *
fbsdkpi_host_map_phys(unsigned long long base, unsigned long size)
{
	void *va;

	va = vm_map_phys(SELF, (void *)(phys_bytes)base, size);
	return va == MAP_FAILED ? NULL : va;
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
