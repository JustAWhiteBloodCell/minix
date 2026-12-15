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

/* Remove the file binding of an object. */
int vm_memobj_unbind(int id)
{
	message m;

	memset(&m, 0, sizeof(m));
	m.m_lsys_vm_memobj.id = id;
	return vm_memobj(&m, VM_MEMOBJ_UNBIND);
}
