/* Calls to the memory objects of VM. See minix/servers/vm/memobj.c. */

#include "syslib.h"

#include <minix/vm.h>
#include <string.h>

static int vm_memobj(message *m, int op)
{
	m->m_lsys_vm_memobj.op = op;
	return _taskcall(VM_PROC_NR, VM_MEMOBJ, m);
}

/* Make an object of 'len' bytes. The caller holds it. */
int vm_memobj_create(size_t len, int flags, int *id)
{
	message m;
	int r;

	memset(&m, 0, sizeof(m));
	m.m_lsys_vm_memobj.len = len;
	m.m_lsys_vm_memobj.flags = flags;
	if((r = vm_memobj(&m, VM_MEMOBJ_CREATE)) == OK)
		*id = m.m_lsys_vm_memobj.id;
	return r;
}

/* Change the size of an object. Pages after the new end are released. */
int vm_memobj_resize(int id, size_t len)
{
	message m;

	memset(&m, 0, sizeof(m));
	m.m_lsys_vm_memobj.id = id;
	m.m_lsys_vm_memobj.len = len;
	return vm_memobj(&m, VM_MEMOBJ_RESIZE);
}

/* Map 'len' bytes of an object from 'offset' into process 'ep', as
 * mmap(2) does with 'prot' and 'flags' (MAP_SHARED or MAP_PRIVATE, and
 * MAP_FIXED).
 */
int vm_memobj_map(int id, endpoint_t ep, void *addr, size_t len,
	off_t offset, int prot, int flags, void **ret)
{
	message m;
	int r;

	memset(&m, 0, sizeof(m));
	m.m_lsys_vm_memobj.id = id;
	m.m_lsys_vm_memobj.ep = ep;
	m.m_lsys_vm_memobj.addr = (vir_bytes) addr;
	m.m_lsys_vm_memobj.len = len;
	m.m_lsys_vm_memobj.offset = offset;
	m.m_lsys_vm_memobj.prot = prot;
	m.m_lsys_vm_memobj.flags = flags;
	if((r = vm_memobj(&m, VM_MEMOBJ_MAP)) == OK)
		*ret = (void *) m.m_lsys_vm_memobj.addr;
	return r;
}

/* Give a hold on an object to process 'ep'. */
int vm_memobj_share(int id, endpoint_t ep)
{
	message m;

	memset(&m, 0, sizeof(m));
	m.m_lsys_vm_memobj.id = id;
	m.m_lsys_vm_memobj.ep = ep;
	return vm_memobj(&m, VM_MEMOBJ_SHARE);
}

/*
 * Give a hold on an object to process 'ep' for its next mmap(2) of the
 * device of the caller: the mapping takes the place of the hold. Then the
 * driver can release its hold before VM maps the object.
 */
int vm_memobj_give(int id, endpoint_t ep)
{
	message m;

	memset(&m, 0, sizeof(m));
	m.m_lsys_vm_memobj.id = id;
	m.m_lsys_vm_memobj.ep = ep;
	return vm_memobj(&m, VM_MEMOBJ_GIVE);
}

/* Release a hold. VM frees the object when nothing refers to it. */
int vm_memobj_release(int id)
{
	message m;

	memset(&m, 0, sizeof(m));
	m.m_lsys_vm_memobj.id = id;
	return vm_memobj(&m, VM_MEMOBJ_RELEASE);
}

/* Bind an object to a file: then mmap(2) of the file maps the object. */
int vm_memobj_bind(int id, dev_t dev, ino_t ino)
{
	message m;

	memset(&m, 0, sizeof(m));
	m.m_lsys_vm_memobj.id = id;
	m.m_lsys_vm_memobj.dev = dev;
	m.m_lsys_vm_memobj.ino = ino;
	return vm_memobj(&m, VM_MEMOBJ_BIND);
}

/*
 * The pages of 'len' bytes at 'offset' of the object become the device
 * memory at 'phys'. The kernel must let the caller use the memory. A
 * process that maps a page already keeps its old page.
 */
int vm_memobj_setphys(int id, off_t offset, phys_bytes phys, size_t len)
{
	message m;

	memset(&m, 0, sizeof(m));
	m.m_lsys_vm_memobj.id = id;
	m.m_lsys_vm_memobj.offset = offset;
	m.m_lsys_vm_memobj.addr = (vir_bytes) phys;
	m.m_lsys_vm_memobj.len = len;
	return vm_memobj(&m, VM_MEMOBJ_SETPHYS);
}

/*
 * The pages of 'len' bytes at 'offset' of object 'id' become the pages of
 * object 'src_id' at 'src_offset'. The caller must hold both objects.
 */
int vm_memobj_link(int id, off_t offset, int src_id, off_t src_offset,
	size_t len)
{
	message m;

	memset(&m, 0, sizeof(m));
	m.m_lsys_vm_memobj.id = id;
	m.m_lsys_vm_memobj.offset = offset;
	m.m_lsys_vm_memobj.flags = src_id;
	m.m_lsys_vm_memobj.addr = (vir_bytes) src_offset;
	m.m_lsys_vm_memobj.len = len;
	return vm_memobj(&m, VM_MEMOBJ_LINK);
}

/*
 * The pages of 'len' bytes at 'offset' of the object become new, clear
 * pages at once. 'flags' can have MAP_CONTIG (physically contiguous),
 * MAP_ALIGNMENT_64KB (contiguous pages that start at a multiple of 64 KB)
 * and MAP_LOWER4G (below 4 GB). If 'high' is not 0, all bytes of the pages
 * are at or below physical address 'high'.
 */
int vm_memobj_alloc(int id, off_t offset, size_t len, int flags,
	phys_bytes high)
{
	message m;

	memset(&m, 0, sizeof(m));
	m.m_lsys_vm_memobj.id = id;
	m.m_lsys_vm_memobj.offset = offset;
	m.m_lsys_vm_memobj.len = len;
	m.m_lsys_vm_memobj.flags = flags;
	m.m_lsys_vm_memobj.addr = high;
	return vm_memobj(&m, VM_MEMOBJ_ALLOC);
}

/* Remove the file binding of an object. */
int vm_memobj_unbind(int id)
{
	message m;

	memset(&m, 0, sizeof(m));
	m.m_lsys_vm_memobj.id = id;
	return vm_memobj(&m, VM_MEMOBJ_UNBIND);
}

/*
 * Remove the pages of 'len' bytes at 'offset' from the object and from all
 * mappings of the object. The next access of a process to such a page
 * gets the page that the object has then: from the pager of the object
 * (vm_memobj_pager()), or a new, clear page.
 */
int vm_memobj_revoke(int id, off_t offset, size_t len)
{
	message m;

	memset(&m, 0, sizeof(m));
	m.m_lsys_vm_memobj.id = id;
	m.m_lsys_vm_memobj.offset = offset;
	m.m_lsys_vm_memobj.len = len;
	return vm_memobj(&m, VM_MEMOBJ_REVOKE);
}

/*
 * If 'on' is set, the caller becomes the pager of the object: VM sends it
 * a VM_MEMOBJ_FAULT request for each page that a process touches and that
 * the object does not have. Else the object has no pager.
 */
int vm_memobj_pager(int id, int on)
{
	message m;

	memset(&m, 0, sizeof(m));
	m.m_lsys_vm_memobj.id = id;
	m.m_lsys_vm_memobj.flags = !!on;
	return vm_memobj(&m, VM_MEMOBJ_PAGER);
}

/*
 * The pager has handled the VM_MEMOBJ_FAULT request for the page at
 * 'offset'. If 'result' is OK, the object has the page; else the processes
 * that wait for the page get SIGSEGV.
 */
int vm_memobj_faulted(int id, off_t offset, int result)
{
	message m;

	memset(&m, 0, sizeof(m));
	m.m_lsys_vm_memobj.id = id;
	m.m_lsys_vm_memobj.offset = offset;
	m.m_lsys_vm_memobj.flags = result;
	return vm_memobj(&m, VM_MEMOBJ_FAULTED);
}

/*
 * Give the number of mappings of the object, with the holds for the next
 * mmap of a device (vm_memobj_give()).
 */
int vm_memobj_maps(int id, int *maps)
{
	message m;
	int r;

	memset(&m, 0, sizeof(m));
	m.m_lsys_vm_memobj.id = id;
	if((r = vm_memobj(&m, VM_MEMOBJ_MAPS)) == OK)
		*maps = m.m_lsys_vm_memobj.len;
	return r;
}

int vm_memobj_cache(int id, int mode)
{
	message m;

	memset(&m, 0, sizeof(m));
	m.m_lsys_vm_memobj.id = id;
	m.m_lsys_vm_memobj.flags = mode;
	return vm_memobj(&m, VM_MEMOBJ_CACHE);
}
