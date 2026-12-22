/* Memory objects.
 *
 * A memory object is a set of pages that does not belong to a process. A
 * system service makes an object, and maps it into one or more processes.
 * The pages stay while the object has a holder, a mapping or a file
 * binding. This gives memory that processes share without copies: graphics
 * buffers, shared memory files (shm_open, memfd_create), dma-buf.
 *
 * The object keeps one reference on each page block that it has. A mapping
 * links the page block of the object into the region of the process, as the
 * cache does. A private mapping copies a page when the process writes it.
 *
 * Holders: the service that makes an object holds it. It can give a hold to
 * another service (MEMOBJ_SHARE). Only a holder can map, resize or bind the
 * object. When a holder exits, VM removes its holds. A holder is a
 * process: its threads act for it. A driver can give a hold to the process
 * that maps its device (MEMOBJ_GIVE): the mapping takes the place of the
 * hold. Then the driver can release the object before VM maps it.
 *
 * Binding: a file server binds an object to a file (device and inode). Then
 * mmap(2) of the file maps the object, also as a writable shared mapping.
 *
 * Devices: for mmap(2) of a character device, VFS asks the driver
 * (CDEV_MMAP). The driver gives an object that it holds, and VM maps it.
 * A holder can set the pages of an object: device memory that the kernel
 * lets it use (MEMOBJ_SETPHYS), the pages of another object that it
 * holds (MEMOBJ_LINK), or new pages that VM allocates at once, if
 * necessary contiguous or below 4 GB (MEMOBJ_ALLOC). VM does not free device memory (PBF_DEVICE). A
 * process that maps a page already keeps its old page.
 *
 * Revoke: a holder removes pages from the object and from all of its
 * mappings (MEMOBJ_REVOKE): a driver that moves a buffer does this. Each
 * object keeps a list of the regions that map it. A process keeps a page
 * that it copied (a written page of a private mapping).
 *
 * Pager: a holder can become the pager of the object (MEMOBJ_PAGER). A page
 * fault on a page that the object does not have then goes to the pager: VM
 * sends a request (VM_MEMOBJ_FAULT) with asynchronous IPC and suspends the
 * process, as for a page of a file. The pager sets the page and replies
 * with MEMOBJ_FAULTED. Without a pager, the object gets a new, clear page.
 * The pager is a process: the faults go to the process of the thread that
 * became the pager. When the object has no mappings and no holds for the
 * next mmap, VM tells the pager (VM_MEMOBJ_UNMAPPED): then it can drop the
 * state of the pages.
 *
 * Cache mode: a holder can set the cache mode of the mappings of the
 * object (MEMOBJ_CACHE): write-back (the default), write-combining or
 * uncached. A driver maps a frame buffer with write-combining. The mode
 * can change only while the object has no mappings and no holds for the
 * next mmap: a page must not have two cache modes.
 *
 * Shared anonymous memory (MAP_SHARED | MAP_ANON) is an object without
 * holders. Its mappings keep it.
 */

#define _SYSTEM 1

#include <minix/com.h>
#include <minix/callnr.h>
#include <minix/type.h>
#include <minix/config.h>
#include <minix/const.h>
#include <minix/sysutil.h>
#include <minix/syslib.h>

#include <sys/mman.h>

#include <errno.h>
#include <assert.h>
#include <string.h>
#include <stdlib.h>

#include "proto.h"
#include "vm.h"
#include "glo.h"
#include "region.h"
#include "util.h"

#define NR_MEMOBJS		1024
#define MEMOBJ_HOLDERS		8
#define MEMOBJ_MAX_PAGES	(256 * 1024)	/* 1 GB with pages of 4 KB */

struct memobj {
	int		mo_in_use;
	int		mo_id;		/* identifier for the services */
	size_t		mo_npages;	/* size of the object in pages */
	struct phys_block **mo_pages;	/* NULL: page not allocated */
	int		mo_flags;	/* MEMOBJ_F_* */
	int		mo_maps;	/* regions that map the object */
	struct {
		endpoint_t	ep;
		int		count;
		int		pending;	/* holds for the next mmap(2)
						 * of a device (MEMOBJ_GIVE) */
	} mo_holders[MEMOBJ_HOLDERS];
	int		mo_bound;	/* bound to a file */
	dev_t		mo_dev;
	ino_t		mo_ino;
	struct vir_region *mo_regions;	/* the regions that map the object */
	int		mo_cache;	/* MEMOBJ_CACHE_* of the mappings */
	int		mo_has_pager;
	endpoint_t	mo_pager;	/* gives the missing pages */
};

static struct memobj memobjs[NR_MEMOBJS];

/* The end of the part of memobjs[] that had an object. Each exit of a process
 * searches the objects, and most systems use a small part of the table.
 */
static struct memobj *memobjs_end = &memobjs[0];
static int memobj_next_id = 1;

/* A page fault that waits for the pager of an object. */
struct memobj_fault {
	int		id;		/* the object */
	size_t		index;		/* the page in the object */
	endpoint_t	who;		/* the process of the fault */
	vfs_callback_t	cb;		/* continues the fault */
	char		state[VFS_REQ_STATELEN];
	struct memobj_fault *next;
};

static struct memobj_fault *memobj_faults;

static void memobj_faults_end(int id, int all, size_t index, int result);

static void memobj_delete(struct vir_region *region);
static int memobj_unreference(struct phys_region *pr);
static int memobj_pagefault(struct vmproc *vmp, struct vir_region *region,
	struct phys_region *ph, int write, vfs_callback_t cb, void *state,
	int len, int *io);
static int memobj_sanitycheck(struct phys_region *pr, const char *file,
	int line);
static int memobj_writable(struct phys_region *pr);
static int memobj_copy(struct vir_region *vr, struct vir_region *newvr);
static void memobj_split(struct vmproc *vmp, struct vir_region *vr,
	struct vir_region *r1, struct vir_region *r2);
static int memobj_lowshrink(struct vir_region *vr, vir_bytes len);
static u32_t memobj_regionid(struct vir_region *vr);
static int memobj_refcount(struct vir_region *vr);
static int memobj_pt_flags(struct vir_region *vr);

struct mem_type mem_type_memobj = {
	.name = "memory object",
	.ev_delete = memobj_delete,
	.ev_unreference = memobj_unreference,
	.ev_pagefault = memobj_pagefault,
	.ev_sanitycheck = memobj_sanitycheck,
	.ev_copy = memobj_copy,
	.ev_split = memobj_split,
	.ev_lowshrink = memobj_lowshrink,
	.writable = memobj_writable,
	.regionid = memobj_regionid,
	.refcount = memobj_refcount,
	.pt_flags = memobj_pt_flags,
};

/*===========================================================================*
 *				memobj_get				     *
 *===========================================================================*/
static struct memobj *memobj_get(int id)
{
	struct memobj *mo;

	for(mo = &memobjs[0]; mo < memobjs_end; mo++)
		if(mo->mo_in_use && mo->mo_id == id)
			return mo;
	return NULL;
}

/*===========================================================================*
 *				memobj_holder				     *
 *===========================================================================*/
static endpoint_t memobj_process(endpoint_t ep)
{
/* The holders of objects are processes: a thread acts for the process that
 * owns its address space.
 */
	int n;

	if(vm_isokendpt(ep, &n) != OK)
		return ep;
	return vm_space(&vmproc[n])->vm_endpoint;
}

static int memobj_holder(struct memobj *mo, endpoint_t ep)
{
/* Give the index of holder 'ep' of 'mo', or -1. */
	int i;

	ep = memobj_process(ep);
	for(i = 0; i < MEMOBJ_HOLDERS; i++)
		if(mo->mo_holders[i].count > 0 && mo->mo_holders[i].ep == ep)
			return i;
	return -1;
}

/*===========================================================================*
 *				memobj_hold				     *
 *===========================================================================*/
static int memobj_hold(struct memobj *mo, endpoint_t ep)
{
	int i;

	if((i = memobj_holder(mo, ep)) >= 0) {
		mo->mo_holders[i].count++;
		return OK;
	}
	for(i = 0; i < MEMOBJ_HOLDERS; i++) {
		if(mo->mo_holders[i].count == 0) {
			mo->mo_holders[i].ep = memobj_process(ep);
			mo->mo_holders[i].count = 1;
			return OK;
		}
	}
	return ENOSPC;
}

/*===========================================================================*
 *				memobj_drop_pages			     *
 *===========================================================================*/
static void memobj_drop_page(struct memobj *mo, size_t index)
{
/* Remove the reference of the object on page 'index'. A page that a
 * process maps stays until the process unmaps it.
 */
	struct phys_block *pb;

	if((pb = mo->mo_pages[index]) == NULL)
		return;
	mo->mo_pages[index] = NULL;
	assert(pb->refcount > 0);
	USE(pb, pb->refcount--;);
	if(pb->refcount == 0) {
		pb_free(pb);
	}
}

static void memobj_drop_pages(struct memobj *mo, size_t from)
{
/* Remove the references of the object on pages 'from' and higher. */
	size_t i;

	for(i = from; i < mo->mo_npages; i++)
		memobj_drop_page(mo, i);
}

static void memobj_add_region(struct memobj *mo, struct vir_region *vr)
{
/* Region 'vr' maps the object. */
	USE(vr,
	vr->param.memobj.obj = mo;
	vr->param.memobj.next = mo->mo_regions;);
	mo->mo_regions = vr;
	mo->mo_maps++;
}

static int memobj_maps(struct memobj *mo)
{
/* The mappings of the object, with the holds for the next mmap. */
	int i, n = mo->mo_maps;

	for(i = 0; i < MEMOBJ_HOLDERS; i++)
		n += mo->mo_holders[i].pending;
	return n;
}

static void memobj_remove_region(struct memobj *mo, struct vir_region *vr)
{
/* Region 'vr' does not map the object any more. */
	struct vir_region **vrp;

	for(vrp = &mo->mo_regions; *vrp != vr; vrp = &(*vrp)->param.memobj.next)
		assert(*vrp != NULL);
	*vrp = vr->param.memobj.next;
	assert(mo->mo_maps > 0);
	mo->mo_maps--;

	if(mo->mo_has_pager && memobj_maps(mo) == 0) {
		message m;
		int r;

		memset(&m, 0, sizeof(m));
		m.m_type = VM_MEMOBJ_UNMAPPED;
		m.m_lsys_vm_memobj.id = mo->mo_id;
		if((r = asynsend3(mo->mo_pager, &m, AMF_NOREPLY)) != OK)
			printf("VM: memobj: send to pager %d failed: %d\n",
			    mo->mo_pager, r);
	}
}

/*===========================================================================*
 *				memobj_check_free			     *
 *===========================================================================*/
static void memobj_check_free(struct memobj *mo)
{
/* Free the object if nothing refers to it. */
	int i;

	if(mo->mo_maps > 0 || mo->mo_bound)
		return;
	for(i = 0; i < MEMOBJ_HOLDERS; i++)
		if(mo->mo_holders[i].count > 0)
			return;

	assert(mo->mo_regions == NULL);
	memobj_faults_end(mo->mo_id, TRUE, 0, EFAULT);
	memobj_drop_pages(mo, 0);
	free(mo->mo_pages);
	memset(mo, 0, sizeof(*mo));
}

/*===========================================================================*
 *				memobj_set_size				     *
 *===========================================================================*/
static int memobj_set_size(struct memobj *mo, size_t len)
{
	struct phys_block **pages;
	size_t npages;

	npages = (len + VM_PAGE_SIZE - 1) / VM_PAGE_SIZE;
	if(npages > MEMOBJ_MAX_PAGES)
		return EFBIG;

	if(npages < mo->mo_npages)
		memobj_drop_pages(mo, npages);

	if(npages != mo->mo_npages) {
		if(npages == 0) {
			free(mo->mo_pages);
			pages = NULL;
		} else if((pages = realloc(mo->mo_pages,
		    npages * sizeof(*pages))) == NULL)
			return ENOMEM;
		if(npages > mo->mo_npages)
			memset(pages + mo->mo_npages, 0,
			    (npages - mo->mo_npages) * sizeof(*pages));
		mo->mo_pages = pages;
		mo->mo_npages = npages;
	}
	return OK;
}

/*===========================================================================*
 *				memobj_map_region			     *
 *===========================================================================*/
static int memobj_map_region(struct memobj *mo, struct vmproc *vmp,
	vir_bytes addr, int mflags, size_t len, u64_t offset, int prot,
	int maywrite, vir_bytes *retaddr)
{
/* Map 'len' bytes of 'mo' from 'offset' into 'vmp'. A private mapping
 * (MAP_PRIVATE) copies a page when the process writes it. If 'maywrite'
 * is set, mprotect(2) can make a shared mapping writable.
 */
	struct vir_region *vr;
	u32_t vrflags;

	if(offset % VM_PAGE_SIZE || len == 0)
		return EINVAL;
	len = roundup(len, VM_PAGE_SIZE);

	vrflags = prot_vrflags(prot);
	if(mflags & MAP_PRIVATE)
		vrflags |= VR_MAYWRITE;
	else {
		vrflags |= VR_SHARED;
		if(maywrite)
			vrflags |= VR_MAYWRITE;
	}

	if(!(vr = mmap_region(vmp, addr, mflags, len, vrflags,
	    &mem_type_memobj, 0)))
		return ENOMEM;

	USE(vr,
	vr->param.memobj.offset = offset;
	vr->param.memobj.private = !!(mflags & MAP_PRIVATE););
	memobj_add_region(mo, vr);

	*retaddr = vr->vaddr;
	return OK;
}

/*===========================================================================*
 *				memobj_find_file			     *
 *===========================================================================*/
static struct memobj *memobj_find_file(dev_t dev, ino_t ino)
{
	struct memobj *mo;

	for(mo = &memobjs[0]; mo < memobjs_end; mo++)
		if(mo->mo_in_use && mo->mo_bound && mo->mo_dev == dev &&
		    mo->mo_ino == ino)
			return mo;
	return NULL;
}

/*===========================================================================*
 *				memobj_mmap_file			     *
 *===========================================================================*/
int memobj_mmap_file(struct vmproc *vmp, dev_t dev, ino_t ino, int fdmode,
	vir_bytes addr, int mflags, size_t len, u64_t offset, int prot,
	vir_bytes *retaddr)
{
/* mmap(2) of a file. Return ENOENT if no object is bound to the file; then
 * the file is a normal file. The file descriptor must allow the access.
 */
	struct memobj *mo;

	if((mo = memobj_find_file(dev, ino)) == NULL)
		return ENOENT;

	if(!(fdmode & R_BIT))
		return EACCES;
	if((prot & PROT_WRITE) && !(mflags & MAP_PRIVATE) && !(fdmode & W_BIT))
		return EACCES;

	return memobj_map_region(mo, vmp, addr, mflags, len, offset, prot,
	    !!(fdmode & W_BIT), retaddr);
}

/*===========================================================================*
 *				memobj_mmap_device			     *
 *===========================================================================*/
int memobj_mmap_device(struct vmproc *vmp, endpoint_t driver, int id,
	u64_t offset, int fdmode, vir_bytes addr, int mflags, size_t len,
	int prot, vir_bytes *retaddr)
{
/* mmap(2) of a character device. The driver gave object 'id' and the
 * offset of the mapping in it. The driver must hold the object, or must
 * have given a hold to the process (MEMOBJ_GIVE). The mapping takes the
 * place of a given hold, also if it fails.
 */
	struct memobj *mo;
	int i, r;

	if((mo = memobj_get(id)) == NULL)
		return ENODEV;
	i = memobj_holder(mo, vm_space(vmp)->vm_endpoint);
	if(i >= 0 && mo->mo_holders[i].pending == 0)
		i = -1;
	if(i < 0 && memobj_holder(mo, driver) < 0)
		return ENODEV;

	if(!(fdmode & R_BIT))
		r = EACCES;
	else if((prot & PROT_WRITE) && !(mflags & MAP_PRIVATE) &&
	    !(fdmode & W_BIT))
		r = EACCES;
	else
		r = memobj_map_region(mo, vmp, addr, mflags, len, offset, prot,
		    !!(fdmode & W_BIT), retaddr);

	if(i >= 0) {
		mo->mo_holders[i].pending--;
		mo->mo_holders[i].count--;
		memobj_check_free(mo);
	}
	return r;
}

/*===========================================================================*
 *				memobj_new				     *
 *===========================================================================*/
static struct memobj *memobj_new(size_t len, int flags)
{
/* Make an object of 'len' bytes, without holders. */
	struct memobj *mo;

	for(mo = &memobjs[0]; mo < &memobjs[NR_MEMOBJS]; mo++)
		if(!mo->mo_in_use)
			break;
	if(mo >= &memobjs[NR_MEMOBJS])
		return NULL;
	memset(mo, 0, sizeof(*mo));
	if(memobj_set_size(mo, len) != OK)
		return NULL;
	mo->mo_in_use = TRUE;
	if(mo >= memobjs_end)
		memobjs_end = mo + 1;
	mo->mo_flags = flags;
	mo->mo_id = memobj_next_id++;
	if(memobj_next_id <= 0)
		memobj_next_id = 1;
	return mo;
}

/*===========================================================================*
 *				memobj_set_page				     *
 *===========================================================================*/
static void memobj_set_page(struct memobj *mo, size_t index,
	struct phys_block *pb)
{
/* Page 'index' of the object becomes 'pb'. Drop the old page. */
	struct phys_block *old;

	if((old = mo->mo_pages[index]) == pb)
		return;
	if(old != NULL) {
		assert(old->refcount > 0);
		USE(old, old->refcount--;);
		if(old->refcount == 0) {
			pb_free(old);
		}
	}
	USE(pb, pb->refcount++;);
	mo->mo_pages[index] = pb;
}

/*===========================================================================*
 *				memobj_range				     *
 *===========================================================================*/
static int memobj_range(struct memobj *mo, u64_t offset, size_t len)
{
/* Check that 'offset' and 'len' are whole pages in the object. */
	if(offset % VM_PAGE_SIZE || len % VM_PAGE_SIZE || len == 0)
		return EINVAL;
	if(offset / VM_PAGE_SIZE > mo->mo_npages ||
	    len / VM_PAGE_SIZE > mo->mo_npages - offset / VM_PAGE_SIZE)
		return EINVAL;
	return OK;
}

/*===========================================================================*
 *				memobj_setphys				     *
 *===========================================================================*/
static int memobj_setphys(struct memobj *mo, endpoint_t caller,
	u64_t offset, phys_bytes phys, size_t len)
{
/* The pages at 'offset' become the device memory at 'phys'. The kernel
 * must let the caller use the memory (the memory ranges of its privilege
 * structure, as for vm_map_phys()).
 */
	struct phys_block *pb;
	size_t i, n;
	int r;

	if((r = memobj_range(mo, offset, len)) != OK)
		return r;
	if(phys % VM_PAGE_SIZE)
		return EINVAL;
	if(sys_privquery_mem(memobj_process(caller), phys, len) != OK)
		return EPERM;
	n = len / VM_PAGE_SIZE;
	for(i = 0; i < n; i++) {
		if((pb = pb_new(phys + i * VM_PAGE_SIZE)) == NULL)
			return ENOMEM;
		USE(pb, pb->flags |= PBF_DEVICE;);
		memobj_set_page(mo, offset / VM_PAGE_SIZE + i, pb);
	}
	return OK;
}

/*===========================================================================*
 *				memobj_alloc				     *
 *===========================================================================*/
static int memobj_alloc(struct memobj *mo, u64_t offset, size_t len,
	int mflags, phys_bytes high)
{
/* The pages at 'offset' become new, clear pages. MAP_CONTIG makes them
 * physically contiguous, MAP_ALIGNMENT_64KB aligns contiguous pages to
 * 64 KB, MAP_LOWER4G puts them below 4 GB. If 'high' is not 0, all bytes
 * of the pages are at or below physical address 'high'.
 */
	struct phys_block *pb;
	phys_clicks page_cl, limit = NO_MEM;
	u32_t paf = PAF_CLEAR;
	size_t i, n;
	int r;

	if((r = memobj_range(mo, offset, len)) != OK)
		return r;
	if(mflags & ~(MAP_CONTIG | MAP_LOWER4G | MAP_ALIGNMENT_64KB))
		return EINVAL;
	if((mflags & MAP_ALIGNMENT_64KB) && !(mflags & MAP_CONTIG))
		return EINVAL;
	if(mflags & MAP_LOWER4G)
		paf |= PAF_LOWER4GB;
	if(mflags & MAP_ALIGNMENT_64KB)
		paf |= PAF_ALIGN64K;
	if(high != 0 && high + 1 != 0)
		limit = (high + 1) / VM_PAGE_SIZE;
	n = len / VM_PAGE_SIZE;
	if(mflags & MAP_CONTIG) {
		if((page_cl = alloc_mem_below(n, paf | PAF_CONTIG, limit)) ==
		    NO_MEM)
			return ENOMEM;
		for(i = 0; i < n; i++) {
			if((pb = pb_new(CLICK2ABS(page_cl + i))) == NULL) {
				/* The pages that have no block yet. */
				free_mem(page_cl + i, n - i);
				return ENOMEM;
			}
			memobj_set_page(mo, offset / VM_PAGE_SIZE + i, pb);
		}
		return OK;
	}
	for(i = 0; i < n; i++) {
		if((page_cl = alloc_mem_below(1, paf, limit)) == NO_MEM)
			return ENOMEM;
		if((pb = pb_new(CLICK2ABS(page_cl))) == NULL) {
			free_mem(page_cl, 1);
			return ENOMEM;
		}
		memobj_set_page(mo, offset / VM_PAGE_SIZE + i, pb);
	}
	return OK;
}

/*===========================================================================*
 *				memobj_link				     *
 *===========================================================================*/
static int memobj_link(struct memobj *mo, u64_t offset, struct memobj *src,
	u64_t src_offset, size_t len)
{
/* The pages at 'offset' become the pages of object 'src' at 'src_offset'.
 * A page of 'src' that does not exist yet is made first.
 */
	struct phys_block *pb;
	phys_bytes page_cl;
	size_t i, n, si;
	int r;

	if((r = memobj_range(mo, offset, len)) != OK ||
	    (r = memobj_range(src, src_offset, len)) != OK)
		return r;
	n = len / VM_PAGE_SIZE;
	for(i = 0; i < n; i++) {
		si = src_offset / VM_PAGE_SIZE + i;
		if((pb = src->mo_pages[si]) == NULL) {
			if((page_cl = alloc_mem(1, PAF_CLEAR)) == NO_MEM)
				return ENOMEM;
			if((pb = pb_new(CLICK2ABS(page_cl))) == NULL) {
				free_mem(page_cl, 1);
				return ENOMEM;
			}
			memobj_set_page(src, si, pb);
		}
		memobj_set_page(mo, offset / VM_PAGE_SIZE + i, pb);
	}
	return OK;
}

/*===========================================================================*
 *				memobj_mmap_anon			     *
 *===========================================================================*/
int memobj_mmap_anon(struct vmproc *vmp, vir_bytes addr, int mflags,
	size_t len, int prot, vir_bytes *retaddr)
{
/* mmap(2) of shared anonymous memory. The object has no holders: the
 * mappings keep it, and the last munmap(2) frees it.
 */
	struct memobj *mo;
	int r;

	if((mo = memobj_new(len, 0)) == NULL)
		return ENOMEM;
	if((r = memobj_map_region(mo, vmp, addr, mflags, len, 0, prot, TRUE,
	    retaddr)) != OK)
		memobj_check_free(mo);
	return r;
}

/*===========================================================================*
 *				memobj_exit				     *
 *===========================================================================*/
static int memobj_revoke(struct memobj *mo, u64_t offset, size_t len)
{
/* Remove the pages of 'len' bytes at 'offset' from the object and from the
 * regions that map them.
 */
	struct vir_region *vr;
	struct phys_region *pr;
	struct phys_block *pb;
	size_t index, end;
	u64_t at;
	vir_bytes voffset;
	int r;

	if((r = memobj_range(mo, offset, len)) != OK)
		return r;
	end = (offset + len) / VM_PAGE_SIZE;
	for(index = offset / VM_PAGE_SIZE; index < end; index++) {
		if((pb = mo->mo_pages[index]) == NULL)
			continue;
		at = (u64_t) index * VM_PAGE_SIZE;
		for(vr = mo->mo_regions; vr; vr = vr->param.memobj.next) {
			if(at < vr->param.memobj.offset ||
			    at - vr->param.memobj.offset >= vr->length)
				continue;
			voffset = at - vr->param.memobj.offset;
			/* A copy of the page stays with the process. */
			if(!(pr = physblock_get(vr, voffset)) || pr->ph != pb)
				continue;
			if(pt_writemap(vr->parent, &vr->parent->vm_pt,
			    vr->vaddr + voffset, MAP_NONE, VM_PAGE_SIZE, 0,
			    WMF_OVERWRITE) != OK)
				panic("memobj_revoke: pt_writemap failed");
			pb_unreferenced(vr, pr, 1);
			SLABFREE(pr);
		}
		memobj_drop_page(mo, index);
	}
	return OK;
}

/*===========================================================================*
 *				memobj_ask_pager			     *
 *===========================================================================*/
static int memobj_ask_pager(struct memobj *mo, struct vmproc *vmp,
	size_t index, int write, vfs_callback_t cb, void *state, int len,
	int *io)
{
/* A process touches page 'index', which the object does not have. Ask the
 * pager for it, and suspend the fault. One request goes to the pager for
 * the faults of a page.
 */
	struct memobj_fault *f, *other;
	message m;
	int r;

	/* The retry after the reply has no callback: the pager did not set
	 * the page.
	 */
	if(!cb)
		return EFAULT;
	assert(len <= VFS_REQ_STATELEN);
	if((f = malloc(sizeof(*f))) == NULL)
		return ENOMEM;
	f->id = mo->mo_id;
	f->index = index;
	f->who = vmp->vm_endpoint;
	f->cb = cb;
	memcpy(f->state, state, len);
	for(other = memobj_faults; other; other = other->next)
		if(other->id == f->id && other->index == index)
			break;
	f->next = memobj_faults;
	memobj_faults = f;

	if(other == NULL) {
		memset(&m, 0, sizeof(m));
		m.m_type = VM_MEMOBJ_FAULT;
		m.m_lsys_vm_memobj.id = mo->mo_id;
		m.m_lsys_vm_memobj.offset = (u64_t) index * VM_PAGE_SIZE;
		m.m_lsys_vm_memobj.flags = write ? VM_MEMOBJ_FAULT_WRITE : 0;
		if((r = asynsend3(mo->mo_pager, &m, AMF_NOREPLY)) != OK) {
			memobj_faults = f->next;
			free(f);
			printf("VM: memobj_ask_pager: send to %d failed: %d\n",
			    mo->mo_pager, r);
			return EFAULT;
		}
	}
	*io = 1;
	return SUSPEND;
}

/*===========================================================================*
 *				memobj_faults_end			     *
 *===========================================================================*/
static void memobj_faults_end(int id, int all, size_t index, int result)
{
/* The faults on page 'index' of object 'id' (all its pages if 'all' is
 * set) continue. The continuation looks at the page again.
 */
	struct memobj_fault *f, **fp, *done = NULL;
	struct vmproc *vmp;
	message m;
	int n;

	/* Take the faults off the list first: a continuation can add a
	 * new fault.
	 */
	for(fp = &memobj_faults; (f = *fp) != NULL; ) {
		if(f->id == id && (all || f->index == index)) {
			*fp = f->next;
			f->next = done;
			done = f;
		} else
			fp = &f->next;
	}
	while((f = done) != NULL) {
		done = f->next;
		vmp = vm_isokendpt(f->who, &n) == OK ? &vmproc[n] : NULL;
		memset(&m, 0, sizeof(m));
		m.VMV_RESULT = result;
		f->cb(vmp, &m, NULL, f->state);
		free(f);
	}
}

/*===========================================================================*
 *				memobj_uses				     *
 *===========================================================================*/
int memobj_uses(endpoint_t ep)
{
/* Tell if memobj_exit() has work for process 'ep'. */
	struct memobj *mo;

	for(mo = &memobjs[0]; mo < memobjs_end; mo++)
		if(mo->mo_in_use &&
		    ((mo->mo_has_pager && mo->mo_pager == ep) ||
		    memobj_holder(mo, ep) >= 0))
			return TRUE;
	return FALSE;
}

/*===========================================================================*
 *				memobj_exit				     *
 *===========================================================================*/
void memobj_exit(endpoint_t ep)
{
/* Process 'ep' exits: remove its holds. Its mappings go with its
 * regions.
 */
	struct memobj *mo;
	int i;

	for(mo = &memobjs[0]; mo < memobjs_end; mo++) {
		if(mo->mo_in_use && mo->mo_has_pager && mo->mo_pager == ep) {
			/* The faults that wait for the pager fail. */
			mo->mo_has_pager = FALSE;
			memobj_faults_end(mo->mo_id, TRUE, 0, EFAULT);
		}
		if(!mo->mo_in_use || (i = memobj_holder(mo, ep)) < 0)
			continue;
		mo->mo_holders[i].count = 0;
		mo->mo_holders[i].pending = 0;
		/* A service that exits does not keep its file bindings. */
		mo->mo_bound = FALSE;
		memobj_check_free(mo);
	}
}

/*===========================================================================*
 *				do_memobj				     *
 *===========================================================================*/
int do_memobj(message *m)
{
	struct memobj *mo = NULL;
	struct vmproc *vmp;
	endpoint_t caller = m->m_source;
	int op, i, r, n;
	vir_bytes addr;

	op = m->m_lsys_vm_memobj.op;

	if(op != VM_MEMOBJ_CREATE) {
		if((mo = memobj_get(m->m_lsys_vm_memobj.id)) == NULL)
			return EINVAL;
		if((i = memobj_holder(mo, caller)) < 0)
			return EPERM;
	}

	switch(op) {
	case VM_MEMOBJ_CREATE:
		if((mo = memobj_new(m->m_lsys_vm_memobj.len,
		    m->m_lsys_vm_memobj.flags)) == NULL)
			return ENOMEM;
		memobj_hold(mo, caller);
		m->m_lsys_vm_memobj.id = mo->mo_id;
		return OK;

	case VM_MEMOBJ_RESIZE:
		return memobj_set_size(mo, m->m_lsys_vm_memobj.len);

	case VM_MEMOBJ_MAP:
		if(vm_isokendpt(m->m_lsys_vm_memobj.ep, &n) != OK)
			return EINVAL;
		vmp = vm_space(&vmproc[n]);
		if((r = memobj_map_region(mo, vmp, m->m_lsys_vm_memobj.addr,
		    m->m_lsys_vm_memobj.flags,
		    m->m_lsys_vm_memobj.len, m->m_lsys_vm_memobj.offset,
		    m->m_lsys_vm_memobj.prot, TRUE, &addr)) != OK)
			return r;
		m->m_lsys_vm_memobj.addr = addr;
		return OK;

	case VM_MEMOBJ_SHARE:
		if(vm_isokendpt(m->m_lsys_vm_memobj.ep, &n) != OK)
			return EINVAL;
		return memobj_hold(mo, m->m_lsys_vm_memobj.ep);

	case VM_MEMOBJ_GIVE:
		if(vm_isokendpt(m->m_lsys_vm_memobj.ep, &n) != OK)
			return EINVAL;
		if((r = memobj_hold(mo, m->m_lsys_vm_memobj.ep)) != OK)
			return r;
		mo->mo_holders[memobj_holder(mo,
		    m->m_lsys_vm_memobj.ep)].pending++;
		return OK;

	case VM_MEMOBJ_RELEASE:
		mo->mo_holders[i].count--;
		memobj_check_free(mo);
		return OK;

	case VM_MEMOBJ_BIND:
		if(memobj_find_file(m->m_lsys_vm_memobj.dev,
		    m->m_lsys_vm_memobj.ino) != NULL)
			return EEXIST;
		mo->mo_bound = TRUE;
		mo->mo_dev = m->m_lsys_vm_memobj.dev;
		mo->mo_ino = m->m_lsys_vm_memobj.ino;
		return OK;

	case VM_MEMOBJ_UNBIND:
		mo->mo_bound = FALSE;
		memobj_check_free(mo);
		return OK;

	case VM_MEMOBJ_SETPHYS:
		return memobj_setphys(mo, caller, m->m_lsys_vm_memobj.offset,
		    (phys_bytes) m->m_lsys_vm_memobj.addr,
		    m->m_lsys_vm_memobj.len);

	case VM_MEMOBJ_ALLOC:
		return memobj_alloc(mo, m->m_lsys_vm_memobj.offset,
		    m->m_lsys_vm_memobj.len, m->m_lsys_vm_memobj.flags,
		    m->m_lsys_vm_memobj.addr);

	case VM_MEMOBJ_LINK: {
		struct memobj *src;

		if((src = memobj_get(m->m_lsys_vm_memobj.flags)) == NULL)
			return EINVAL;
		if(memobj_holder(src, caller) < 0)
			return EPERM;
		return memobj_link(mo, m->m_lsys_vm_memobj.offset, src,
		    (u64_t) m->m_lsys_vm_memobj.addr, m->m_lsys_vm_memobj.len);
	}

	case VM_MEMOBJ_MAPS:
		m->m_lsys_vm_memobj.len = memobj_maps(mo);
		return OK;

	case VM_MEMOBJ_CACHE: {
		int cache = m->m_lsys_vm_memobj.flags;

		if(cache != MEMOBJ_CACHE_WB && cache != MEMOBJ_CACHE_WC &&
		    cache != MEMOBJ_CACHE_UC)
			return EINVAL;
		if(cache != mo->mo_cache && memobj_maps(mo) > 0)
			return EBUSY;
		mo->mo_cache = cache;
		return OK;
	}

	case VM_MEMOBJ_REVOKE:
		return memobj_revoke(mo, m->m_lsys_vm_memobj.offset,
		    m->m_lsys_vm_memobj.len);

	case VM_MEMOBJ_PAGER:
		if(m->m_lsys_vm_memobj.flags) {
			mo->mo_has_pager = TRUE;
			mo->mo_pager = memobj_process(caller);
		} else if(mo->mo_has_pager &&
		    mo->mo_pager == memobj_process(caller)) {
			mo->mo_has_pager = FALSE;
			memobj_faults_end(mo->mo_id, TRUE, 0, EFAULT);
		}
		return OK;

	case VM_MEMOBJ_FAULTED: {
		u64_t offset = m->m_lsys_vm_memobj.offset;

		if(!mo->mo_has_pager || mo->mo_pager != memobj_process(caller))
			return EPERM;
		if(offset % VM_PAGE_SIZE ||
		    offset / VM_PAGE_SIZE >= mo->mo_npages)
			return EINVAL;
		memobj_faults_end(mo->mo_id, FALSE, offset / VM_PAGE_SIZE,
		    m->m_lsys_vm_memobj.flags);
		return OK;
	}

	default:
		return EINVAL;
	}
}

/*===========================================================================*
 *				memory type functions			     *
 *===========================================================================*/
static int memobj_pt_flags(struct vir_region *vr)
{
	struct memobj *mo = vr->param.memobj.obj;
	int cache = mo != NULL ? mo->mo_cache : MEMOBJ_CACHE_WB;

	switch(cache) {
	case MEMOBJ_CACHE_WC:
		return PTF_WRITECOMB;
	case MEMOBJ_CACHE_UC:
		return PTF_NOCACHE;
	default:
#if defined(__arm__)
		return ARM_VM_PTE_CACHED;
#else
		return 0;
#endif
	}
}

static void memobj_delete(struct vir_region *region)
{
	struct memobj *mo = region->param.memobj.obj;

	if(mo == NULL)
		return;		/* a region that a failed split made */
	memobj_remove_region(mo, region);
	memobj_check_free(mo);
}

static int memobj_unreference(struct phys_region *pr)
{
	/* The object and all mappings have released the page. */
	assert(pr->ph->refcount == 0);
	if(pr->ph->phys != MAP_NONE && !(pr->ph->flags & PBF_DEVICE))
		free_mem(ABS2CLICK(pr->ph->phys), 1);
	return OK;
}

static int memobj_pagefault(struct vmproc *vmp, struct vir_region *region,
	struct phys_region *ph, int write, vfs_callback_t cb, void *state,
	int len, int *io)
{
	struct memobj *mo = region->param.memobj.obj;
	struct phys_block *pb;
	phys_bytes page_cl;
	u64_t index;

	index = (region->param.memobj.offset + ph->offset) / VM_PAGE_SIZE;
	if(index >= mo->mo_npages)
		return EFAULT;		/* beyond the end of the object */

	if(ph->ph->phys == MAP_NONE) {
		if((pb = mo->mo_pages[index]) == NULL && mo->mo_has_pager)
			return memobj_ask_pager(mo, vmp, index, write, cb,
			    state, len, io);
		if(pb == NULL) {
			/* The first use of the page: the block of the
			 * mapping becomes the block of the object.
			 */
			if((page_cl = alloc_mem(1, PAF_CLEAR)) == NO_MEM)
				return ENOMEM;
			USE(ph->ph,
			ph->ph->phys = CLICK2ABS(page_cl);
			ph->ph->refcount++;);
			mo->mo_pages[index] = ph->ph;
		} else {
			pb_unreferenced(region, ph, 0);
			pb_link(ph, pb, ph->offset, region);
		}
	}

	if(write && region->param.memobj.private)
		return mem_cow(region, ph, MAP_NONE, MAP_NONE);

	return OK;
}

static int memobj_sanitycheck(struct phys_region *pr, const char *file,
	int line)
{
	if(pr->ph->flags & PBF_DEVICE)
		return OK;
	MYASSERT(usedpages_add(pr->ph->phys, VM_PAGE_SIZE) == OK);
	return OK;
}

static int memobj_writable(struct phys_region *pr)
{
	/* A private mapping copies the page of the object at a write. */
	if(pr->parent->param.memobj.private)
		return 0;
	return pr->ph->phys != MAP_NONE;
}

static int memobj_copy(struct vir_region *vr, struct vir_region *newvr)
{
	/* fork(2): the child maps the same object. */
	USE(newvr, newvr->param.memobj = vr->param.memobj;);
	memobj_add_region(vr->param.memobj.obj, newvr);
	return OK;
}

static void memobj_split(struct vmproc *vmp, struct vir_region *vr,
	struct vir_region *r1, struct vir_region *r2)
{
	USE(r1, r1->param.memobj = vr->param.memobj;);
	USE(r2, r2->param.memobj = vr->param.memobj;
	r2->param.memobj.offset += r1->length;);
	/* map_free() of 'vr' removes the mapping of 'vr'. */
	memobj_add_region(vr->param.memobj.obj, r1);
	memobj_add_region(vr->param.memobj.obj, r2);
}

static int memobj_lowshrink(struct vir_region *vr, vir_bytes len)
{
	USE(vr, vr->param.memobj.offset += len;);
	return OK;
}

static u32_t memobj_regionid(struct vir_region *vr)
{
	return vr->param.memobj.obj->mo_id;
}

static int memobj_refcount(struct vir_region *vr)
{
	return vr->param.memobj.obj->mo_maps;
}
