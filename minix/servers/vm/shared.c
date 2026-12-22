/* The requests that a thread of VM handles in shared mode, at the same time as
 * other threads (docs/vm-threads.md): the calls of PM for fork(2) and _exit(2),
 * and the calls of a user process that change its own private memory: brk(2),
 * munmap(2), mprotect(2), and mmap(2) without a file. pagefault_shared()
 * (pagefaults.c) does this for page faults.
 *
 * A request locks one space. It first examines the space and holds the memory
 * that it can need. If it cannot use shared mode, it changes nothing, and the
 * thread handles the request in exclusive mode.
 */

#define _SYSTEM 1

#include <minix/callnr.h>
#include <minix/com.h>
#include <minix/config.h>
#include <minix/const.h>
#include <minix/ipc.h>
#include <minix/syslib.h>
#include <minix/sysutil.h>
#include <minix/type.h>
#include <sys/mman.h>
#include <sys/param.h>

#include <assert.h>
#include <errno.h>

#include "glo.h"
#include "proto.h"
#include "region.h"
#include "util.h"
#include "vm.h"
#include "vmthread.h"

/* The result of a request that needs exclusive mode. No call returns it. */
#define NOT_SHARED	1

/* What a request in shared mode can use (alloc_shared_hold()). */
struct hold {
	int	pages;		/* pages that it allocates: an estimate */
	int	frees;		/* pages that it frees: a limit */
};

/*===========================================================================*
 *				space_lock				     *
 *===========================================================================*/
static struct vmproc *space_lock(endpoint_t ep)
{
/* Lock the space of user process or thread 'ep'. Return NULL if there is no such
 * process, or if a different thread keeps the lock.
 */
	struct vmproc *vmp;
	int p;

	if (vm_isokendpt(ep, &p) != OK || !vm_is_user(&vmproc[p]))
		return NULL;
	vmp = vm_space(&vmproc[p]);
	if (!vm_space_trylock(vmp))
		return NULL;
	/* The process can end before this thread gets the lock. */
	if (vm_isokendpt(ep, &p) == OK && vm_space(&vmproc[p]) == vmp)
		return vmp;
	vm_space_unlock(vmp);
	return NULL;
}

/*===========================================================================*
 *				space_hold				     *
 *===========================================================================*/
static int space_hold(struct vmproc *vmp, struct hold *h, vir_bytes start,
	vir_bytes end)
{
/* Hold the memory for a copy or a change of the regions in ['start', 'end').
 * Return FALSE if this needs exclusive mode. A region that is only partly in the
 * range counts in full: a split makes a new phys_region for each of its pages.
 */
	struct vir_region *vr;
	region_iter iter;
	vir_bytes pages = 0;
	int regions = 0, nodes = 0;

	region_start_iter_least(&vmp->vm_regions_avl, &iter);
	while ((vr = region_get_iter(&iter)) != NULL && vr->vaddr < end) {
		region_incr_iter(&iter);
		if (vr->vaddr + vr->length <= start)
			continue;
		if (!region_is_private(vr))
			return FALSE;
		regions++;
		nodes += vr->slots.ps_nodes;
		pages += MIN(vr->length / VM_PAGE_SIZE,
		    slots_max(&vr->slots));
	}
	pages = MIN(pages, vmp->vm_total / VM_PAGE_SIZE);

	/* An allocated page of slabs has at least 7 nodes, 20 regions, or 60
	 * phys_regions.
	 */
	h->pages = pages / 60 + regions / 20 + nodes / 7 + VM_PT_TABLES(vmp) +
	    16;
	/* Each page has a phys_region and a phys_block. In the worst case, the
	 * free of each object also frees a page of slabs.
	 */
	h->frees = 3 * pages + regions + nodes + VM_PT_TABLES(vmp) + 16;
	return alloc_shared_hold(h->pages, h->frees);
}

/*===========================================================================*
 *				fork_shared				     *
 *===========================================================================*/
static int fork_shared(message *m)
{
/* The child needs no lock: PM gives its slot to one VM_FORK, and no request can
 * name the child before PM gets the reply.
 */
	struct vmproc *vmp;
	struct hold h;
	int r = NOT_SHARED;

	if ((vmp = space_lock(m->VMF_ENDPOINT)) == NULL)
		return NOT_SHARED;
	if (space_hold(vmp, &h, 0, ~(vir_bytes) 0)) {
		/* do_fork() removes the child if there is no memory. */
		if ((r = do_fork(m)) == ENOMEM)
			r = NOT_SHARED;
		pt_inhibit_clear();
		alloc_shared_drop(h.pages, h.frees);
	}
	vm_space_unlock(vmp);
	return r;
}

/*===========================================================================*
 *				willexit_shared				     *
 *===========================================================================*/
static int willexit_shared(message *m)
{
/* The lock waits for the requests of the space that are in progress: after the
 * reply, VM makes no kernel call that needs the process.
 */
	struct vmproc *vmp;
	int r;

	if ((vmp = space_lock(m->VMWE_ENDPOINT)) == NULL)
		return NOT_SHARED;
	r = do_willexit(m);
	vm_space_unlock(vmp);
	return r;
}

/*===========================================================================*
 *				exit_shared				     *
 *===========================================================================*/
static int exit_shared(message *m)
{
	struct vmproc *vmp;
	struct hold h;
	int r = NOT_SHARED;

	if ((vmp = space_lock(m->VME_ENDPOINT)) == NULL)
		return NOT_SHARED;
	if (vmp->vm_endpoint != m->VME_ENDPOINT) {
		/* A thread: its space stays. */
		r = do_exit(m);
	} else if (!memobj_uses(vmp->vm_endpoint) &&
	    space_hold(vmp, &h, 0, ~(vir_bytes) 0)) {
		r = do_exit(m);
		alloc_shared_drop(h.pages, h.frees);
	}
	vm_space_unlock(vmp);
	return r;
}

/*===========================================================================*
 *				memory_shared				     *
 *===========================================================================*/
static int memory_shared(message *m)
{
/* brk(2), munmap(2), mprotect(2) or mmap(2) of a user process for itself. If
 * there is no memory, the thread does the call again in exclusive mode: a part of
 * the range then already has its new state, which does no harm.
 */
	struct vmproc *vmp;
	struct hold h;
	vir_bytes start = 0, end = 0;
	int (*call)(message *);
	int r = NOT_SHARED;

	switch (m->m_type) {
	case VM_BRK:
		/* A new region, or a longer anonymous region. */
		call = do_brk;
		break;
	case VM_MUNMAP:
		call = do_munmap;
		start = (vir_bytes) m->VMUM_ADDR;
		end = start + m->VMUM_LEN;
		break;
	case VM_MPROTECT:
		call = do_mprotect;
		start = (vir_bytes) m->m_mmap.addr;
		end = start + m->m_mmap.len;
		break;
	case VM_MMAP:
		if ((m->m_mmap.flags & ~MAP_FIXED) !=
		    (MAP_ANON | MAP_PRIVATE) || m->m_mmap.fd != -1)
			return NOT_SHARED;
		call = do_mmap;
		if (m->m_mmap.flags & MAP_FIXED) {
			start = (vir_bytes) m->m_mmap.addr;
			end = start + m->m_mmap.len;
		}
		break;
	default:
		return NOT_SHARED;
	}
	if (end < start)
		return NOT_SHARED;

	if ((vmp = space_lock(m->m_source)) == NULL)
		return NOT_SHARED;
	if (!vm_is_ending(m->m_source) &&
	    acl_check(vmp, m->m_type - VM_RQ_BASE) == OK &&
	    space_hold(vmp, &h, start, end)) {
		alloc_set_user(TRUE);
		if ((r = call(m)) == ENOMEM)
			r = NOT_SHARED;
		pt_inhibit_clear();
		alloc_shared_drop(h.pages, h.frees);
	}
	vm_space_unlock(vmp);
	return r;
}

/*===========================================================================*
 *				request_shared				     *
 *===========================================================================*/
int request_shared(message *m)
{
/* Handle a request in shared mode, and reply to it. The caller does not have the
 * VM lock. Return FALSE if the request needs exclusive mode.
 */
	const endpoint_t who = m->m_source;
	int r = NOT_SHARED;

	vm_lock_shared();
	if (who != PM_PROC_NR)
		r = memory_shared(m);
	else if (m->m_type == VM_FORK)
		r = fork_shared(m);
	else if (m->m_type == VM_WILLEXIT)
		r = willexit_shared(m);
	else if (m->m_type == VM_EXIT)
		r = exit_shared(m);
	vm_unlock_shared();
	if (r == NOT_SHARED)
		return FALSE;

	/* The entry to exclusive mode closes the files that lost their last
	 * mapping. VFS gets these requests before the caller gets the reply.
	 */
	if (fdref_must_reap()) {
		vm_lock();
		vm_unlock();
	}

	m->m_type = r;
	/* A signal can end a user process now: this thread has no lock. */
	if ((r = ipc_send(who, m)) != OK && r != EDEADSRCDST)
		panic("VM: the reply to %d failed: %d", who, r);
	return TRUE;
}
