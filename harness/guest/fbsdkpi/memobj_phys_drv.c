/*
 * A test character driver for the pages of memory objects that a driver
 * sets (VM_MEMOBJ_LINK, VM_MEMOBJ_SETPHYS). A driver of a graphics device
 * gives buffers in RAM and device memory (the aperture, the registers) to
 * mmap(2).
 *
 * The driver makes the object "ram" (one page, mapped in the driver) and
 * the object "mix" (two pages): page 0 of "mix" is page 0 of "ram"
 * (MEMOBJ_LINK), and page 1 is the first page of the BAR of the edu device
 * (MEMOBJ_SETPHYS). mmap(2) of the device maps "mix". read(2) gives the
 * text of "ram" as the driver sees it. VM must refuse MEMOBJ_SETPHYS for
 * memory that the kernel does not let the driver use; the driver writes
 * "FAIL" to the file of its first argument if VM accepts it, else "ready".
 *
 * The main thread makes the objects, and a second thread sets the pages: a
 * thread of a process has an endpoint of its own, and VM must take it as
 * the process that holds the objects. The FreeBSD driver shim sets pages
 * from its worker threads.
 */
#include <minix/drivers.h>
#include <minix/chardriver.h>
#include <minix/vm.h>
#include <machine/pci.h>
#include <sys/mman.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define EDU_VID		0x1234
#define EDU_DID		0x11e8
#define PAGE		4096

static int ram_obj, mix_obj;
static char *ram_map;
static const char *out_path;

static void report(const char *text)
{
	int fd;

	if ((fd = open(out_path, O_WRONLY | O_APPEND)) >= 0) {
		write(fd, text, strlen(text));
		close(fd);
	}
}

static int drv_open(devminor_t minor, int access, endpoint_t user)
{
	return OK;
}

static int drv_close(devminor_t minor)
{
	return OK;
}

static ssize_t drv_read(devminor_t minor, u64_t pos, endpoint_t endpt,
	cp_grant_id_t grant, size_t size, int flags, cdev_id_t id)
{
	int r;

	if (pos >= PAGE)
		return 0;
	if (size > PAGE - pos)
		size = PAGE - pos;
	if ((r = sys_safecopyto(endpt, grant, 0, (vir_bytes)(ram_map + pos),
	    size)) != OK)
		return r;
	return size;
}

static int drv_mmap(devminor_t minor, u64_t offset, size_t len, int access,
	endpoint_t user, int *memobj, u64_t *memobj_offset)
{
	if (offset > 2 * PAGE || len > 2 * PAGE - offset)
		return EINVAL;
	*memobj = mix_obj;
	*memobj_offset = offset;
	return OK;
}

static struct chardriver drv_tab = {
	.cdr_open	= drv_open,
	.cdr_close	= drv_close,
	.cdr_read	= drv_read,
	.cdr_mmap	= drv_mmap,
};

static int find_edu(phys_bytes *bar)
{
	phys_bytes base, size;
	u16_t vid, did;
	int devind, ioflag, r;

	pci_init();
	for (r = pci_first_dev(&devind, &vid, &did); r != 0;
	    r = pci_next_dev(&devind, &vid, &did))
		if (vid == EDU_VID && did == EDU_DID)
			break;
	if (r == 0)
		return ENODEV;
	pci_reserve(devind);
	if ((r = pci_get_bar(devind, PCI_BAR, &base, &size, &ioflag)) != OK)
		return r;
	*bar = base;
	return OK;
}

static phys_bytes edu_bar;

/* Set the pages of "mix" (a thread that is not the main thread). */
static void *set_pages(void *arg)
{
	static int r;

	if ((r = vm_memobj_link(mix_obj, 0, ram_obj, 0, PAGE)) != OK) {
		report("FAIL: vm_memobj_link from a thread\n");
		return &r;
	}
	if ((r = vm_memobj_setphys(mix_obj, PAGE, edu_bar, PAGE)) != OK) {
		report("FAIL: vm_memobj_setphys of the BAR from a thread\n");
		return &r;
	}
	return &r;
}

static int drv_init(int type, sef_init_info_t *info)
{
	phys_bytes bar;
	pthread_t tid;
	void *p, *res;
	int r;

	if ((r = find_edu(&bar)) != OK) {
		report("FAIL: no edu device\n");
		return r;
	}
	if ((r = vm_memobj_create(PAGE, 0, &ram_obj)) != OK ||
	    (r = vm_memobj_create(2 * PAGE, 0, &mix_obj)) != OK) {
		report("FAIL: vm_memobj_create\n");
		return r;
	}
	if ((r = vm_memobj_map(ram_obj, sef_self(), NULL, PAGE, 0,
	    PROT_READ | PROT_WRITE, MAP_SHARED, &p)) != OK) {
		report("FAIL: vm_memobj_map\n");
		return r;
	}
	ram_map = p;
	strcpy(ram_map, "ram page of the driver");
	edu_bar = bar;
	if ((r = pthread_create(&tid, NULL, set_pages, NULL)) != 0) {
		report("FAIL: pthread_create\n");
		return EGENERIC;
	}
	pthread_join(tid, &res);
	if ((r = *(int *)res) != OK)
		return r;
	/* Page 1 of RAM is not memory of the driver. */
	if (vm_memobj_setphys(mix_obj, PAGE, PAGE, PAGE) != EPERM)
		report("FAIL: VM accepts MEMOBJ_SETPHYS of RAM\n");
	if (vm_memobj_link(mix_obj, 0, ram_obj, PAGE, PAGE) != EINVAL)
		report("FAIL: VM accepts MEMOBJ_LINK beyond the object\n");
	report("ready\n");
	chardriver_announce();
	return OK;
}

int main(int argc, char **argv)
{
	out_path = argc > 1 ? argv[1] : "/dev/null";
	sef_setcb_init_fresh(drv_init);
	sef_setcb_signal_handler(sef_cb_signal_handler_term);
	sef_startup();
	chardriver_task(&drv_tab);
	return 0;
}
