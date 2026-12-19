/*
 * A test character driver for CDEV_MMAP. It holds a memory object of two
 * pages, and gives it for mmap(2). read(2) of the device returns the bytes
 * of the object, as the driver sees them through its own mapping. An open
 * of minor 1 makes a clone device (CDEV_CLONED) with minor 2. mmap(2) at
 * GIVE_OFFSET gives a new object of one page: the driver gives a hold to
 * the process (vm_memobj_give()) and releases its own hold before VM maps
 * the object.
 *
 * mmap(2) at PAGER_OFFSET gives an object of two pages that has the driver
 * as its pager (vm_memobj_pager()). The object has no pages at first: at a
 * fault request (VM_MEMOBJ_FAULT) the driver links the page of the current
 * generation from the object 'src' ("pager page N gen G"). The driver does
 * not map the paged object itself: a fault of the driver on it would wait
 * for the driver. A write(2) to the device is a command:
 *   'r'  revoke the pages of the paged object; the next generation starts
 *   'f'  revoke the pages, and fail the next fault requests
 *   'R'  revoke page 0 of the object of offset 0 (an object without pager)
 */
#include <minix/drivers.h>
#include <minix/chardriver.h>
#include <minix/vm.h>
#include <sys/mman.h>
#include <string.h>

#define OBJ_SIZE	(2 * 4096)
#define GIVE_OFFSET	0x100000

#define PAGER_OFFSET	0x200000
#define PAGER_PAGES	2
#define GENERATIONS	2

static int obj;
static char *obj_map;
static int pobj, src, gen, fail;

static int drv_open(devminor_t minor, int access, endpoint_t user)
{
	if (minor == 1)
		return CDEV_CLONED | 2;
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

	if (pos >= OBJ_SIZE)
		return 0;
	if (size > OBJ_SIZE - pos)
		size = OBJ_SIZE - pos;
	if ((r = sys_safecopyto(endpt, grant, 0, (vir_bytes)(obj_map + pos),
	    size)) != OK)
		return r;
	return size;
}

static ssize_t drv_write(devminor_t minor, u64_t pos, endpoint_t endpt,
	cp_grant_id_t grant, size_t size, int flags, cdev_id_t id)
{
	char cmd;
	int r;

	if (size < 1)
		return EINVAL;
	if ((r = sys_safecopyfrom(endpt, grant, 0, (vir_bytes)&cmd, 1)) != OK)
		return r;
	switch (cmd) {
	case 'r':
	case 'f':
		if ((r = vm_memobj_revoke(pobj, 0, PAGER_PAGES * 4096)) != OK)
			return r;
		gen = (gen + 1) % GENERATIONS;
		fail = cmd == 'f';
		break;
	case 'R':
		if ((r = vm_memobj_revoke(obj, 0, 4096)) != OK)
			return r;
		break;
	default:
		return EINVAL;
	}
	return size;
}

/* A request of VM for a page of the paged object. */
static void drv_other(message *m, int ipc_status)
{
	u64_t off;
	int r;

	if (m->m_source != VM_PROC_NR || m->m_type != VM_MEMOBJ_FAULT ||
	    m->m_lsys_vm_memobj.id != pobj)
		return;
	off = m->m_lsys_vm_memobj.offset;
	if (fail)
		r = EFAULT;
	else
		r = vm_memobj_link(pobj, off, src,
		    off + gen * PAGER_PAGES * 4096, 4096);
	if (vm_memobj_faulted(pobj, off, r) != OK)
		printf("memobj_drv: vm_memobj_faulted failed\n");
}

static int drv_mmap(devminor_t minor, u64_t offset, size_t len, int access,
	endpoint_t user, int *memobj, u64_t *memobj_offset)
{
	void *p;
	int id, r;

	if (offset == GIVE_OFFSET) {
		if (len > 4096)
			return EINVAL;
		if ((r = vm_memobj_create(4096, 0, &id)) != OK)
			return r;
		if ((r = vm_memobj_map(id, sef_self(), NULL, 4096, 0,
		    PROT_READ | PROT_WRITE, MAP_SHARED, &p)) == OK) {
			strcpy(p, "given page");
			munmap(p, 4096);
			r = vm_memobj_give(id, user);
		}
		vm_memobj_release(id);
		*memobj = id;
		*memobj_offset = 0;
		return r;
	}
	if (offset >= PAGER_OFFSET) {
		offset -= PAGER_OFFSET;
		if (offset > PAGER_PAGES * 4096 ||
		    len > PAGER_PAGES * 4096 - offset)
			return EINVAL;
		*memobj = pobj;
		*memobj_offset = offset;
		return OK;
	}
	if (offset > OBJ_SIZE || len > OBJ_SIZE - offset)
		return EINVAL;
	*memobj = obj;
	*memobj_offset = offset;
	return OK;
}

static struct chardriver drv_tab = {
	.cdr_open	= drv_open,
	.cdr_close	= drv_close,
	.cdr_read	= drv_read,
	.cdr_write	= drv_write,
	.cdr_mmap	= drv_mmap,
	.cdr_other	= drv_other,
};

static int drv_init(int type, sef_init_info_t *info)
{
	void *p;
	int r;

	if ((r = vm_memobj_create(OBJ_SIZE, 0, &obj)) != OK)
		return r;
	if ((r = vm_memobj_map(obj, sef_self(), NULL, OBJ_SIZE, 0,
	    PROT_READ | PROT_WRITE, MAP_SHARED, &p)) != OK)
		return r;
	obj_map = p;
	strcpy(obj_map, "device page 0");
	strcpy(obj_map + 4096, "device page 1");

	/* The pages of each generation of the paged object. */
	if ((r = vm_memobj_create(GENERATIONS * PAGER_PAGES * 4096, 0,
	    &src)) != OK ||
	    (r = vm_memobj_map(src, sef_self(), NULL,
	    GENERATIONS * PAGER_PAGES * 4096, 0, PROT_READ | PROT_WRITE,
	    MAP_SHARED, &p)) != OK)
		return r;
	for (r = 0; r < GENERATIONS * PAGER_PAGES; r++) {
		char *s = (char *)p + r * 4096;

		strcpy(s, "pager page 0 gen 0");
		s[11] += r % PAGER_PAGES;
		s[17] += r / PAGER_PAGES;
	}
	if ((r = vm_memobj_create(PAGER_PAGES * 4096, 0, &pobj)) != OK ||
	    (r = vm_memobj_pager(pobj, 1)) != OK)
		return r;
	chardriver_announce();
	return OK;
}

int main(void)
{
	sef_setcb_init_fresh(drv_init);
	sef_setcb_signal_handler(sef_cb_signal_handler_term);
	sef_startup();
	chardriver_task(&drv_tab);
	return 0;
}
