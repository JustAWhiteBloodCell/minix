/*
 * Memory objects of the NetBSD kernel programming interface (uao), and
 * the sysctl functions.
 *
 * An anonymous memory object is zeroed memory of the process. A mapping
 * of an object into the kernel map (uvm_map) gives the memory of the
 * object; the process has one address space.
 */
#include <nbkpi.h>

struct vm_map *kernel_map;

static struct uvm_object *uobjs;

struct uvm_object *
uao_create(vsize_t size, int flags)
{
	struct uvm_object *uobj;

	(void)flags;
	uobj = kmem_zalloc(sizeof(*uobj), KM_SLEEP);
	uobj->uo_size = size;
	uobj->uo_mem = kmem_zalloc(size, KM_SLEEP);
	uobj->uo_refs = 1;
	uobj->uo_next = uobjs;
	uobjs = uobj;
	return uobj;
}

void
uao_reference(struct uvm_object *uobj)
{
	uobj->uo_refs++;
}

void
uao_detach(struct uvm_object *uobj)
{
	struct uvm_object **up;

	KASSERT(uobj->uo_refs > 0);
	if (--uobj->uo_refs > 0)
		return;
	for (up = &uobjs; *up != NULL; up = &(*up)->uo_next) {
		if (*up == uobj) {
			*up = uobj->uo_next;
			break;
		}
	}
	kmem_free(uobj->uo_mem, uobj->uo_size);
	kmem_free(uobj, sizeof(*uobj));
}

/* Map a whole object. The mapping keeps the reference of the caller. */
int
uvm_map(struct vm_map *map, vaddr_t *startp, vsize_t size,
    struct uvm_object *uobj, voff_t off, vsize_t align, int flags)
{
	(void)map; (void)align; (void)flags;
	if (uobj == NULL || off != 0 || size > uobj->uo_size)
		return EINVAL;
	*startp = (vaddr_t)uobj->uo_mem;
	return 0;
}

int
uvm_map_pageable(struct vm_map *map, vaddr_t start, vaddr_t end,
    bool new_pageable, int flags)
{
	/* The memory of the process is always resident. */
	(void)map; (void)start; (void)end; (void)new_pageable; (void)flags;
	return 0;
}

/* Remove a mapping: release the reference of the mapping. */
void
uvm_unmap(struct vm_map *map, vaddr_t start, vaddr_t end)
{
	struct uvm_object *uobj;

	(void)map; (void)end;
	for (uobj = uobjs; uobj != NULL; uobj = uobj->uo_next) {
		if ((vaddr_t)uobj->uo_mem == start) {
			uao_detach(uobj);
			return;
		}
	}
	panic("uvm_unmap: no mapping at %#lx", (unsigned long)start);
}

/*
 * The process has no sysctl tree. sysctl_createv() gives a node, so that
 * the driver can make the nodes below it, and the nodes do nothing.
 */
int
sysctl_createv(struct sysctllog **log, int cflags,
    const struct sysctlnode **rnode, const struct sysctlnode **cnode,
    int flags, int type, const char *name, const char *desc,
    int (*func)(SYSCTLFN_PROTO), u_quad_t qv, void *newp, size_t newlen,
    ...)
{
	static struct sysctlnode node;

	(void)log; (void)cflags; (void)rnode; (void)flags; (void)type;
	(void)name; (void)desc; (void)func; (void)qv; (void)newp; (void)newlen;
	if (cnode != NULL)
		*cnode = &node;
	return 0;
}

void
sysctl_teardown(struct sysctllog **log)
{
	(void)log;
}

int
sysctl_lookup(SYSCTLFN_ARGS)
{
	(void)name; (void)namelen; (void)oldp; (void)oldlenp; (void)newp;
	(void)newlen; (void)oname; (void)l; (void)rnode;
	return EOPNOTSUPP;
}
