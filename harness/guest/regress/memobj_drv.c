/*
 * A test character driver for CDEV_MMAP. It holds a memory object of two
 * pages, and gives it for mmap(2). read(2) of the device returns the bytes
 * of the object, as the driver sees them through its own mapping. An open
 * of minor 1 makes a clone device (CDEV_CLONED) with minor 2. mmap(2) at
 * GIVE_OFFSET gives a new object of one page: the driver gives a hold to
 * the process (vm_memobj_give()) and releases its own hold before VM maps
 * the object.
 */
#include <minix/drivers.h>
#include <minix/chardriver.h>
#include <minix/vm.h>
#include <sys/mman.h>
#include <string.h>

#define OBJ_SIZE	(2 * 4096)
#define GIVE_OFFSET	0x100000

static int obj;
static char *obj_map;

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
	.cdr_mmap	= drv_mmap,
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
