
/* This file implements the methods of memory-mapped files. */

#include <assert.h>

#include "proto.h"
#include "vm.h"
#include "region.h"
#include "glo.h"
#include "cache.h"

/* These functions are static so as to not pollute the
 * global namespace, and are accessed through their function
 * pointers.
 */

static void mappedfile_split(struct vmproc *vmp, struct vir_region *vr,
	struct vir_region *r1, struct vir_region *r2);
static int mappedfile_unreference(struct phys_region *pr);
static int mappedfile_pagefault(struct vmproc *vmp, struct vir_region *region, 
       struct phys_region *ph, int write, vfs_callback_t callback, void *state,
       int len, int *io);
static int mappedfile_sanitycheck(struct phys_region *pr, const char *file, int line);
static int mappedfile_writable(struct phys_region *pr);
static int mappedfile_copy(struct vir_region *vr, struct vir_region *newvr);
static int mappedfile_lowshrink(struct vir_region *vr, vir_bytes len);
static void mappedfile_delete(struct vir_region *region);
static int mappedfile_pt_flags(struct vir_region *vr);
static void mappedfile_release(struct vir_region *vr, vir_bytes start,
	vir_bytes len);

struct mem_type mem_type_mappedfile = {
	.name = "file-mapped memory",
	.ev_unreference = mappedfile_unreference,
	.ev_pagefault = mappedfile_pagefault,
	.ev_sanitycheck = mappedfile_sanitycheck,
	.ev_copy = mappedfile_copy,
	.writable = mappedfile_writable,
	.ev_split = mappedfile_split,
	.ev_lowshrink = mappedfile_lowshrink,
	.ev_delete = mappedfile_delete,
	.pt_flags = mappedfile_pt_flags,
	.ev_release = mappedfile_release,
};

/*
 * Shared file mappings (VR_SHARED) map the pages of the cache directly: these
 * are the blocks of the file system. The file system must know which blocks a
 * process changes. Thus the first write to a page sends a poke request
 * (VMVFSREQ_FDPOKE): the file system gives the page a disk block, also in a
 * hole of the file, and marks the block dirty. Then VM marks the page
 * PBF_DIRTY and maps it writable. The file system can write the block to the
 * disk before the process stops writing to the page, so msync(2), munmap(2)
 * and the exit of the process poke the dirty pages again
 * (mappedfile_writeback).
 */

static int mappedfile_pt_flags(struct vir_region *vr){
#if defined(__arm__)
	return ARM_VM_PTE_CACHED;
#else
	return 0;
#endif
}

static int mappedfile_unreference(struct phys_region *pr)
{
	assert(pr->ph->refcount == 0);
	if(pr->ph->phys != MAP_NONE)
		free_mem(ABS2CLICK(pr->ph->phys), 1);
	return OK;
}

static int cow_block(struct vmproc *vmp, struct vir_region *region,
	struct phys_region *ph, u16_t clearend)
{
	int r;

	if((r=mem_cow(region, ph, MAP_NONE, MAP_NONE)) != OK) {
		printf("mappedfile_pagefault: COW failed\n");
		return r;
	}

	/* After COW we are a normal piece of anonymous memory. */
	ph->memtype = &mem_type_anon;

	if(clearend) {
		phys_bytes phaddr = ph->ph->phys, po = VM_PAGE_SIZE-clearend;
		assert(clearend < VM_PAGE_SIZE);
		phaddr += po;
		if(sys_memset(NONE, 0, phaddr, clearend) != OK) {
			panic("cow_block: clearend failed\n");
		}
	}

	return OK;
}

/*
 * A write to a page of a shared file mapping. Map the block of the file
 * system writable; first poke the page if the cache does not have the block.
 */
static int shared_write(struct vmproc *vmp, struct vir_region *region,
	struct phys_region *ph, vfs_callback_t cb, void *state, int statelen,
	int *io)
{
	struct fdref *ref = region->param.file.fdref;
	u64_t file_offset = region->param.file.offset + ph->offset;
	struct cached_page *cp;

	assert(ref->ino != VMC_NO_INODE);

	/* A page of a hole is VMSF_ONCE: it has no disk block. */
	cp = find_cached_page_byino(ref->dev, ref->ino, file_offset, 1);
	if(cp && !(cp->flags & VMSF_ONCE)) {
		if(ph->ph != cp->page) {
			pb_unreferenced(region, ph, 0);
			pb_link(ph, cp->page, ph->offset, region);
		}
		cp->page->flags |= PBF_DIRTY;
		return OK;
	}

	/* After the poke, the retry has no callback. If the cache still does
	 * not have the block, the page is past the end of the file.
	 */
	if(!cb)
		return EFAULT;

	if(vfs_request(VMVFSREQ_FDPOKE, ref->fd, vmp, file_offset,
	    VM_PAGE_SIZE, cb, NULL, state, statelen) != OK) {
		printf("VM: shared_write: vfs_request failed\n");
		return ENOMEM;
	}
	*io = 1;
	return SUSPEND;
}

static int mappedfile_pagefault(struct vmproc *vmp, struct vir_region *region,
	struct phys_region *ph, int write, vfs_callback_t cb,
	void *state, int statelen, int *io)
{
	u32_t allocflags;
	int procfd = region->param.file.fdref->fd;

	if(write && (region->flags & VR_SHARED))
		return shared_write(vmp, region, ph, cb, state, statelen, io);

	allocflags = vrallocflags(region->flags);

	assert(ph->ph->refcount > 0);
	assert(region->param.file.inited);
	assert(region->param.file.fdref);
	assert(region->param.file.fdref->dev != NO_DEV);

	/* Totally new block? Create it. */
	if(ph->ph->phys == MAP_NONE) {
		struct cached_page *cp;
		u64_t referenced_offset =
			region->param.file.offset + ph->offset;
		if(region->param.file.fdref->ino == VMC_NO_INODE) {
			cp = find_cached_page_bydev(region->param.file.fdref->dev,
				referenced_offset, VMC_NO_INODE, 0, 1);
		} else {
			cp = find_cached_page_byino(region->param.file.fdref->dev,
				region->param.file.fdref->ino, referenced_offset, 1);
		}
		/*
		 * Normally, a cache hit saves a round-trip to the file system
		 * to load the page.  However, if the page in the VM cache is
		 * marked for one-time use, then force a round-trip through the
		 * file system anyway, so that the FS can update the page by
		 * by readding it to the cache.  Thus, for one-time use pages,
		 * no caching is performed.  This approach is correct even in
		 * the light of concurrent requests and disappearing processes
		 * but relies on VM requests to VFS being fully serialized.
		 */
		if(cp && (!cb || !(cp->flags & VMSF_ONCE))) {
			int result = OK;
			pb_unreferenced(region, ph, 0);
			pb_link(ph, cp->page, ph->offset, region);

			if(roundup(ph->offset+region->param.file.clearend,
				VM_PAGE_SIZE) >= region->length) {
				result = cow_block(vmp, region, ph,
					region->param.file.clearend);
			} else if(result == OK && write) {
				result = cow_block(vmp, region, ph, 0);
			}

			/* Discard one-use pages after mapping them in. */
			if (result == OK && (cp->flags & VMSF_ONCE))
				rmcache(cp);

			return result;
		}

		if(!cb) {
#if 0
			printf("VM: mem_file: no callback, returning EFAULT\n");
			sys_diagctl_stacktrace(vmp->vm_endpoint);
#endif
			return EFAULT;
		}

                if(vfs_request(VMVFSREQ_FDIO, procfd, vmp, referenced_offset,
			VM_PAGE_SIZE, cb, NULL, state, statelen) != OK) {
			printf("VM: mappedfile_pagefault: vfs_request failed\n");
			return ENOMEM;
		}
		*io = 1;
		return SUSPEND;
	}

	if(!write) {
#if 0
		printf("mappedfile_pagefault: nonwrite fault?\n");
#endif
		return OK;
	}

	return cow_block(vmp, region, ph, 0);
}

static int mappedfile_sanitycheck(struct phys_region *pr, const char *file, int line)
{
	MYASSERT(usedpages_add(pr->ph->phys, VM_PAGE_SIZE) == OK);
	return OK;
}

static int mappedfile_writable(struct phys_region *pr)
{
	/* Only the poked pages of a shared mapping are writable. The other
	 * pages are copied on write, or poked first.
	 */
	return (pr->parent->flags & VR_SHARED) && (pr->ph->flags & PBF_DIRTY);
}

/*
 * Poke the dirty pages of [start, start + len) of a shared file mapping again,
 * so that the file system writes them to the disk. Each run of dirty pages is
 * one request. With VMVFS_POKE_SYNC in 'flags', the file system writes its
 * dirty blocks after the last request. VFS handles the requests in order, so
 * 'cb' is called after the last request ends. Return the number of requests,
 * or a negative error code.
 */
static int page_dirty(struct vir_region *region, vir_bytes off)
{
	struct phys_region *pr;

	return (pr = physblock_get(region, off)) != NULL &&
	    pr->ph->phys != MAP_NONE && (pr->ph->flags & PBF_DIRTY);
}

int mappedfile_writeback(struct vir_region *region, vir_bytes start,
	vir_bytes len, int flags, vfs_callback_t cb, void *state, int statelen)
{
	struct fdref *ref;
	vir_bytes off, run, end = start + len, last_end = 0;
	int requests = 0, last;

	if(region->def_memtype != &mem_type_mappedfile ||
	    !(region->flags & VR_SHARED) || !region->param.file.inited)
		return 0;
	ref = region->param.file.fdref;
	assert(!(start % VM_PAGE_SIZE));

	/* The end of the last dirty page: the last request is there. */
	for(off = start; off < end; off += VM_PAGE_SIZE)
		if(page_dirty(region, off))
			last_end = off + VM_PAGE_SIZE;

	for(off = start; off < last_end; off += run) {
		if(!page_dirty(region, off)) {
			run = VM_PAGE_SIZE;
			continue;
		}
		for(run = VM_PAGE_SIZE; off + run < last_end &&
		    page_dirty(region, off + run); run += VM_PAGE_SIZE)
			;
		last = (off + run == last_end);
		if(vfs_request_flags(VMVFSREQ_FDPOKE, ref->fd, region->parent,
		    region->param.file.offset + off, run, last ? flags : 0,
		    last ? cb : NULL, NULL, last ? state : NULL,
		    last ? statelen : 0) != OK)
			return ENOMEM;
		requests++;
	}

	return requests;
}

static void mappedfile_release(struct vir_region *region, vir_bytes start,
	vir_bytes len)
{

	/* munmap(2), or the exit of the process: write back. */
	if(mappedfile_writeback(region, start, len, 0, NULL, NULL, 0) < 0)
		printf("VM: no memory for the write-back of a mapping\n");
}

int mappedfile_copy(struct vir_region *vr, struct vir_region *newvr)
{
	assert(vr->param.file.inited);
	mappedfile_setfile(newvr->parent, newvr, vr->param.file.fdref->fd,
		vr->param.file.offset,
		vr->param.file.fdref->dev, vr->param.file.fdref->ino,
		vr->param.file.clearend, 0, 0);
	assert(newvr->param.file.inited);

	return OK;
}

int mappedfile_setfile(struct vmproc *owner,
	struct vir_region *region, int fd, u64_t offset,
	dev_t dev, ino_t ino, u16_t clearend, int prefill, int mayclosefd)
{
	vir_bytes vaddr;
	struct fdref *newref;

	newref = fdref_dedup_or_new(owner, ino, dev, fd, mayclosefd);

	assert(newref);
	assert(!region->param.file.inited);
	assert(dev != NO_DEV);
	fdref_ref(newref, region);
	region->param.file.offset = offset;
	region->param.file.clearend = clearend;
	region->param.file.inited = 1;

	if(!prefill) return OK;

	for(vaddr = 0; vaddr < region->length; vaddr+=VM_PAGE_SIZE) {
		struct cached_page *cp = NULL;
		struct phys_region *pr;
		u64_t referenced_offset = offset + vaddr;

		if(roundup(vaddr+region->param.file.clearend,
			VM_PAGE_SIZE) >= region->length) {
			break;
		}

		if(ino == VMC_NO_INODE) {
			cp = find_cached_page_bydev(dev, referenced_offset,
			  	VMC_NO_INODE, 0, 1);
		} else {
			cp = find_cached_page_byino(dev, ino,
				referenced_offset, 1);
		}
		/*
		 * If we get a hit for a page that is to be used only once,
		 * then either we found a stale page (due to a process dying
		 * before a requested once-page could be mapped in) or this is
		 * a rare case of concurrent requests for the same page.  In
		 * both cases, force the page to be obtained from its FS later.
		 */
		if(!cp || (cp->flags & VMSF_ONCE)) continue;
		if(!(pr = pb_reference(cp->page, vaddr, region,
			&mem_type_mappedfile))) {
			printf("mappedfile_setfile: pb_reference failed\n");
			break;
		}
		if(map_ph_writept(region->parent, region, pr) != OK) {
			printf("mappedfile_setfile: map_ph_writept failed\n");
			break;
		}
	}

	return OK;
}

static void mappedfile_split(struct vmproc *vmp, struct vir_region *vr,
	struct vir_region *r1, struct vir_region *r2)
{
	assert(!r1->param.file.inited);
	assert(!r2->param.file.inited);
	assert(vr->param.file.inited);
	assert(r1->length + r2->length == vr->length);
	assert(vr->def_memtype == &mem_type_mappedfile);
	assert(r1->def_memtype == &mem_type_mappedfile);
	assert(r2->def_memtype == &mem_type_mappedfile);

	r1->param.file = vr->param.file;
	r2->param.file = vr->param.file;

	fdref_ref(vr->param.file.fdref, r1);
	fdref_ref(vr->param.file.fdref, r2);

	r1->param.file.clearend = 0;
	r2->param.file.offset += r1->length;

	assert(r1->param.file.inited);
	assert(r2->param.file.inited);
}

static int mappedfile_lowshrink(struct vir_region *vr, vir_bytes len)
{
	assert(vr->param.file.inited);
	vr->param.file.offset += len;
	return OK;
}

static void mappedfile_delete(struct vir_region *region)
{
	assert(region->def_memtype == &mem_type_mappedfile);
	assert(region->param.file.inited);
	assert(region->param.file.fdref);
	fdref_deref(region);
	region->param.file.inited = 0;
}
