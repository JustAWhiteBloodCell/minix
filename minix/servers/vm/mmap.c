
#define _SYSTEM 1

#include <minix/callnr.h>
#include <minix/com.h>
#include <minix/config.h>
#include <minix/const.h>
#include <minix/ds.h>
#include <minix/endpoint.h>
#include <minix/minlib.h>
#include <minix/type.h>
#include <minix/ipc.h>
#include <minix/sysutil.h>
#include <minix/syslib.h>
#include <minix/safecopies.h>
#include <minix/bitmap.h>
#include <minix/debug.h>

#include <machine/vmparam.h>

#include <sys/mman.h>
#include <sys/param.h>

#include <errno.h>
#include <assert.h>
#include <string.h>
#include <stdio.h>
#include <fcntl.h>

#include "glo.h"
#include "proto.h"
#include "util.h"
#include "region.h"


struct vir_region *mmap_region(struct vmproc *vmp, vir_bytes addr,
	u32_t vmm_flags, size_t len, u32_t vrflags,
	mem_type_t *mt, int execpriv)
{
	u32_t mfflags = 0;
	struct vir_region *vr = NULL;

	if(vmm_flags & MAP_LOWER16M) vrflags |= VR_LOWER16MB;
	if(vmm_flags & MAP_LOWER1M)  vrflags |= VR_LOWER1MB;
	if(vmm_flags & MAP_LOWER4G)  vrflags |= VR_LOWER4GB;
	if(vmm_flags & MAP_ALIGNMENT_64KB) vrflags |= VR_PHYS64K;
	if(vmm_flags & MAP_PREALLOC) mfflags |= MF_PREALLOC;
	if(vmm_flags & MAP_UNINITIALIZED) {
		if(!execpriv) return NULL;
		vrflags |= VR_UNINITIALIZED;
	}

	if(len <= 0) {
		return NULL;
	}

	if(len % VM_PAGE_SIZE)
		len += VM_PAGE_SIZE - (len % VM_PAGE_SIZE);

	if (addr && (vmm_flags & MAP_FIXED)) {
		int r = map_unmap_range(vmp, addr, len);
		if(r != OK) {
			printf("mmap_region: map_unmap_range failed (%d)\n", r);
			return NULL;
		}
	}

	if (addr || (vmm_flags & MAP_FIXED)) {
		/* An address is given, first try at that address. */
		vr = map_page_region(vmp, addr, 0, len,
			vrflags, mfflags, mt);
		if(!vr && (vmm_flags & MAP_FIXED))
			return NULL;
	}

	if (!vr) {
		/* No address given or address already in use. */
		vr = map_page_region(vmp, VM_MMAPBASE, VM_MMAPTOP, len,
			vrflags, mfflags, mt);
	}

	return vr;
}

/*
 * Give the region flags for the protection 'prot' of mmap(2) or mprotect(2).
 * The page tables of i386 cannot give write without read, or read without
 * execute: these protections give more access.
 */
u32_t prot_vrflags(int prot)
{

	if(!(prot & (PROT_READ | PROT_WRITE | PROT_EXEC)))
		return VR_NOACCESS;
	if(prot & PROT_WRITE)
		return VR_WRITABLE;
	return 0;
}

static int mmap_file(struct vmproc *vmp,
	int vmfd, off_t file_offset, int flags,
	ino_t ino, dev_t dev, u64_t filesize, vir_bytes addr, vir_bytes len,
	vir_bytes *retaddr, u16_t clearend, u32_t vrflags, int mayclosefd)
{
/* VFS has replied to a VMVFSREQ_FDLOOKUP request. */
	struct vir_region *vr;
	u64_t page_offset;
	int result = OK;

	/* A private mapping is a copy: the process may write to it after
	 * mprotect(2), also if the file is read-only.
	 */
	if(!(flags & MAP_SHARED))
		vrflags |= VR_MAYWRITE;

	/* Do some page alignments. */
	if((page_offset = (file_offset % VM_PAGE_SIZE))) {
		file_offset -= page_offset;
		len += page_offset;
	}

	len = roundup(len, VM_PAGE_SIZE);

	/* All numbers should be page-aligned now. */
	assert(!(len % VM_PAGE_SIZE));
	assert(!(filesize % VM_PAGE_SIZE));
	assert(!(file_offset % VM_PAGE_SIZE));

#if 0
	/* XXX ld.so relies on longer-than-file mapping */
	if((u64_t) len + file_offset > filesize) {
		printf("VM: truncating mmap dev 0x%x ino %d beyond file size in %d; offset %llu, len %lu, size %llu; ",
			dev, ino, vmp->vm_endpoint,
			file_offset, len, filesize);
		len = filesize - file_offset;
		return EINVAL;
	}
#endif

	if(!(vr = mmap_region(vmp, addr, flags, len,
		vrflags, &mem_type_mappedfile, 0))) {
		result = ENOMEM;
	} else {
		*retaddr = vr->vaddr + page_offset;
		result = OK;

		mappedfile_setfile(vmp, vr, vmfd,
			file_offset, dev, ino, clearend, 1, mayclosefd);
	}

	return result;
}

int do_vfs_mmap(message *m)
{
	vir_bytes v;
	struct vmproc *vmp;
	int r, n;
	u16_t clearend, flags = 0;

	/* It might be disabled */
	if(!enable_filemap) return ENXIO;

	clearend = m->m_vm_vfs_mmap.clearend;
	flags = m->m_vm_vfs_mmap.flags;

	if((r=vm_isokendpt(m->m_vm_vfs_mmap.who, &n)) != OK)
		panic("bad ep %d from vfs", m->m_vm_vfs_mmap.who);
	vmp = vm_space(&vmproc[n]);

	return mmap_file(vmp, m->m_vm_vfs_mmap.fd, m->m_vm_vfs_mmap.offset,
		MAP_PRIVATE | MAP_FIXED,
		m->m_vm_vfs_mmap.ino, m->m_vm_vfs_mmap.dev,
		(u64_t) LONG_MAX * VM_PAGE_SIZE,
		m->m_vm_vfs_mmap.vaddr, m->m_vm_vfs_mmap.len, &v,
		clearend, (flags & MVM_WRITABLE) ? VR_WRITABLE : 0, 0);
}

/* Close the file descriptor that VFS gave VM for a mapping that does not
 * use it.
 */
static void close_vfs_fd(struct vmproc *vmp, int fd)
{
	if(vfs_request(VMVFSREQ_FDCLOSE, fd, vmp, 0, 0, NULL, NULL, NULL, 0)
	    != OK)
		panic("VM: could not close fd %d of VFS", fd);
}

static void mmap_file_cont(struct vmproc *vmp, message *replymsg, void *cbarg,
	void *origmsg_v)
{
	message *origmsg = (message *) origmsg_v;
	message mmap_reply;
	int result;
	vir_bytes v = (vir_bytes) MAP_FAILED;
	endpoint_t dest;

	/* No process waits for the mapping if a signal ended it. VMP is NULL if
	 * its memory is free already: the close then goes in the name of VFS.
	 */
	dest = (vmp != NULL && (origmsg->m_mmap.flags & MAP_THIRDPARTY)) ?
	    vmp->vm_endpoint : origmsg->m_source;
	if(vmp == NULL || vm_is_ending(dest)) {
		if(replymsg->VMV_RESULT == OK)
			close_vfs_fd(vmp != NULL ? vmp : &vmproc[VFS_PROC_NR],
			    replymsg->VMV_FD);
		return;
	}

	if(replymsg->VMV_RESULT != OK) {
#if 0   /* Noisy diagnostic for mmap() by ld.so */
		printf("VM: VFS reply failed (%d)\n", replymsg->VMV_RESULT);
		sys_diagctl_stacktrace(vmp->vm_endpoint);
#endif
		result = replymsg->VMV_RESULT;
	} else if(replymsg->VMV_MEMOBJ == 0 &&
	    !(replymsg->VMV_FDMODE & R_BIT)) {
		/* POSIX: the descriptor of a file mapping must be open for
		 * reading, whatever the protection.
		 */
		close_vfs_fd(vmp, replymsg->VMV_FD);
		result = EACCES;
	} else if(replymsg->VMV_MEMOBJ != 0) {
		/* A character device gave a memory object. */
		result = memobj_mmap_device(vmp, replymsg->VMV_DRIVER,
		    replymsg->VMV_MEMOBJ, replymsg->VMV_MEMOBJ_OFFSET,
		    replymsg->VMV_FDMODE, (vir_bytes) origmsg->m_mmap.addr,
		    origmsg->m_mmap.flags, origmsg->m_mmap.len,
		    origmsg->m_mmap.prot, &v);
		close_vfs_fd(vmp, replymsg->VMV_FD);
	} else if((result = memobj_mmap_file(vmp, replymsg->VMV_DEV,
	    replymsg->VMV_INO, replymsg->VMV_FDMODE,
	    (vir_bytes) origmsg->m_mmap.addr, origmsg->m_mmap.flags,
	    origmsg->m_mmap.len, origmsg->m_mmap.offset,
	    origmsg->m_mmap.prot, &v)) != ENOENT) {
		/* A memory object is bound to the file. The mapping does
		 * not use the file descriptor.
		 */
		close_vfs_fd(vmp, replymsg->VMV_FD);
	} else if((origmsg->m_mmap.flags & MAP_SHARED) &&
	    (origmsg->m_mmap.prot & PROT_WRITE) &&
	    !(replymsg->VMV_FDMODE & W_BIT)) {
		/* A shared writable mapping needs a writable descriptor. */
		close_vfs_fd(vmp, replymsg->VMV_FD);
		result = EACCES;
	} else if((origmsg->m_mmap.flags & MAP_SHARED) &&
	    (origmsg->m_mmap.prot & PROT_WRITE) &&
	    !(replymsg->VMV_FDMODE & VMV_FDMODE_POKE)) {
		/* The file system cannot take the changes (no REQ_POKE). */
		close_vfs_fd(vmp, replymsg->VMV_FD);
		result = ENODEV;
	} else {
		u32_t vrflags = prot_vrflags(origmsg->m_mmap.prot);

		/* A shared mapping maps the pages of the cache. mprotect(2)
		 * can make it writable if the descriptor is writable and the
		 * file system can take the changes.
		 */
		if(origmsg->m_mmap.flags & MAP_SHARED) {
			vrflags |= VR_SHARED;
			if((replymsg->VMV_FDMODE & W_BIT) &&
			    (replymsg->VMV_FDMODE & VMV_FDMODE_POKE))
				vrflags |= VR_MAYWRITE;
		}

		/* Finish mmap */
		result = mmap_file(vmp, replymsg->VMV_FD, origmsg->m_mmap.offset,
			origmsg->m_mmap.flags, 
			replymsg->VMV_INO, replymsg->VMV_DEV,
			(u64_t) replymsg->VMV_SIZE_PAGES*PAGE_SIZE,
			(vir_bytes) origmsg->m_mmap.addr,
			origmsg->m_mmap.len, &v, 0, vrflags, 1);
	}

	/* Unblock requesting process. */
	memset(&mmap_reply, 0, sizeof(mmap_reply));
	mmap_reply.m_type = result;
	mmap_reply.m_mmap.retaddr = (void *) v;

	if(ipc_send(dest, &mmap_reply) != OK)
		panic("VM: mmap_file_cont: ipc_send() failed");
}

/*===========================================================================*
 *				do_mmap			     		     *
 *===========================================================================*/
int do_mmap(message *m)
{
	int r, n;
	struct vmproc *vmp;
	vir_bytes addr = (vir_bytes) m->m_mmap.addr;
	struct vir_region *vr = NULL;
	int execpriv = 0;
	size_t len = (vir_bytes) m->m_mmap.len;

	/* RS and VFS can do slightly more special mmap() things */
	if(m->m_source == VFS_PROC_NR || m->m_source == RS_PROC_NR)
		execpriv = 1;

	if(m->m_mmap.flags & MAP_THIRDPARTY) {
		if(!execpriv) return EPERM;
		if((r=vm_isokendpt(m->m_mmap.forwhom, &n)) != OK)
			return ESRCH;
	} else {
		/* regular mmap, i.e. for caller */
		if((r=vm_isokendpt(m->m_source, &n)) != OK) {
			panic("do_mmap: message from strange source: %d",
				m->m_source);
		}
	}

	vmp = vm_space(&vmproc[n]);

	/* "SUSv3 specifies that mmap() should fail if length is 0" */
	if(len <= 0) {
		return EINVAL;
	}

	/* POSIX: a fixed address must be a multiple of the page size. */
	if((m->m_mmap.flags & MAP_FIXED) && (addr % VM_PAGE_SIZE) != 0)
		return EINVAL;

	if(m->m_mmap.fd == -1 || (m->m_mmap.flags & MAP_ANON)) {
		/* actual memory in some form */
		mem_type_t *mt = NULL;

		if(m->m_mmap.fd != -1) {
			printf("VM: mmap: fd %d, len 0x%zx\n", m->m_mmap.fd, len);
			return EINVAL;
		}

		/* Contiguous phys memory has to be preallocated. */
		if((m->m_mmap.flags & (MAP_CONTIG|MAP_PREALLOC)) == MAP_CONTIG) {
			return EINVAL;
		}

		/* Shared anonymous memory: the pages stay shared with the
		 * children of the process after fork(2).
		 */
		if((m->m_mmap.flags & (MAP_SHARED|MAP_CONTIG|MAP_PREALLOC))
		    == MAP_SHARED) {
			vir_bytes v;

			if((r = memobj_mmap_anon(vmp, addr, m->m_mmap.flags,
			    len, m->m_mmap.prot, &v)) != OK)
				return r;
			m->m_mmap.retaddr = (void *) v;
			return OK;
		}

		if(m->m_mmap.flags & MAP_CONTIG) {
			mt = &mem_type_anon_contig;
		} else	mt = &mem_type_anon;

		if(!(vr = mmap_region(vmp, addr, m->m_mmap.flags, len,
			VR_ANON | VR_MAYWRITE | prot_vrflags(m->m_mmap.prot),
			mt, execpriv))) {
			return ENOMEM;
		}
	} else {
		/* File mapping might be disabled */
		if(!enable_filemap) return ENXIO;

		/* VFS gives a character device the range to map. */
		if(vfs_request(VMVFSREQ_FDLOOKUP, m->m_mmap.fd, vmp,
			m->m_mmap.offset, len,
			mmap_file_cont, NULL, m, sizeof(*m)) != OK) {
			printf("VM: vfs_request for mmap failed\n");
			return ENXIO;
		}

		/* request queued; don't reply. */
		return SUSPEND;
	}

	/* Return mapping, as seen from process. */
	m->m_mmap.retaddr = (void *) vr->vaddr;

	return OK;
}

/*===========================================================================*
 *				map_perm_check		     		     *
 *===========================================================================*/
static int map_perm_check(endpoint_t caller, endpoint_t target,
	phys_bytes physaddr, phys_bytes len)
{
	int r;

	/* TTY and memory are allowed to do anything.
	 * They have to be special cases as they have to be able to do
	 * anything; TTY even on behalf of anyone for the TIOCMAPMEM
	 * ioctl. MEM just for itself.
	 */
	if(caller == TTY_PROC_NR)
		return OK;
	if(caller == MEM_PROC_NR)
		return OK;

	/* Anyone else needs explicit permission from the kernel (ultimately
	 * set by PCI).
	 */
	r = sys_privquery_mem(target, physaddr, len);

	return r;
}

/*===========================================================================*
 *				do_map_phys		     		     *
 *===========================================================================*/
int do_map_phys(message *m)
{
	int r, n;
	struct vmproc *vmp;
	endpoint_t target;
	struct vir_region *vr;
	vir_bytes len;
	phys_bytes startaddr;
	size_t offset;
	int cache;

	target = m->m_lsys_vm_map_phys.ep;
	len = m->m_lsys_vm_map_phys.len;

	if (len <= 0) return EINVAL;

	if(target == SELF)
		target = m->m_source;

	if((r=vm_isokendpt(target, &n)) != OK)
		return EINVAL;

	startaddr = (vir_bytes)m->m_lsys_vm_map_phys.phaddr;

	switch(m->m_lsys_vm_map_phys.cache) {
	case MEMOBJ_CACHE_WB:	cache = 0;		break;
	case MEMOBJ_CACHE_WC:	cache = VR_WRITECOMB;	break;
	case MEMOBJ_CACHE_UC:	cache = VR_UNCACHED;	break;
	default:		return EINVAL;
	}

	/* First check permission, then round range down/up. Caller can't
	 * help it if we can't map in lower than page granularity.
	 */
	if(map_perm_check(m->m_source, target, startaddr, len) != OK) {
		printf("VM: unauthorized mapping of 0x%lx by %d for %d\n",
			startaddr, m->m_source, target);
		return EPERM;
	}

	vmp = vm_space(&vmproc[n]);

	offset = startaddr % VM_PAGE_SIZE;
	len += offset;
	startaddr -= offset;

	if(len % VM_PAGE_SIZE)
		len += VM_PAGE_SIZE - (len % VM_PAGE_SIZE);

	if(!(vr = map_page_region(vmp, VM_MMAPBASE, VM_MMAPTOP, len,
		VR_DIRECT | VR_WRITABLE | cache, 0, &mem_type_directphys))) {
		return ENOMEM;
	}

	phys_setphys(vr, startaddr);

	m->m_lsys_vm_map_phys.reply = (void *) (vr->vaddr + offset);

	return OK;
}

/*===========================================================================*
 *				do_remap		     		     *
 *===========================================================================*/
int do_remap(message *m)
{
	int dn, sn;
	vir_bytes da, sa;
	size_t size;
	u32_t flags;
	struct vir_region *src_region, *vr;
	struct vmproc *dvmp, *svmp;
	int r;
	int readonly;

	if(m->m_type == VM_REMAP)
		readonly = 0;
	else if(m->m_type == VM_REMAP_RO)
		readonly = 1;
	else panic("do_remap: can't be");

	da = (vir_bytes) m->m_lsys_vm_vmremap.dest_addr;
	sa = (vir_bytes) m->m_lsys_vm_vmremap.src_addr;
	size = m->m_lsys_vm_vmremap.size;

	if (size <= 0) return EINVAL;

	if ((r = vm_isokendpt((endpoint_t) m->m_lsys_vm_vmremap.destination, &dn)) != OK)
		return EINVAL;
	if ((r = vm_isokendpt((endpoint_t) m->m_lsys_vm_vmremap.source, &sn)) != OK)
		return EINVAL;

	dvmp = vm_space(&vmproc[dn]);
	svmp = vm_space(&vmproc[sn]);

	if (!(src_region = map_lookup(svmp, sa, NULL)))
		return EINVAL;

	if(src_region->vaddr != sa) {
		printf("VM: do_remap: not start of region.\n");
		return EFAULT;
	}

	if (size % VM_PAGE_SIZE)  
		size += VM_PAGE_SIZE - size % VM_PAGE_SIZE;

	if(size != src_region->length) {
		printf("VM: do_remap: not size of region.\n");
		return EFAULT;
	}

	flags = VR_SHARED;
	if(!readonly)
		flags |= VR_WRITABLE;

	if(da)
		vr = map_page_region(dvmp, da, 0, size, flags, 0,
			&mem_type_shared);
	else
		vr = map_page_region(dvmp, VM_MMAPBASE, VM_MMAPTOP, size,
			flags, 0, &mem_type_shared);

	if(!vr) {
		printf("VM: re-map of shared area failed\n");
		return ENOMEM;
	}

	shared_setsource(vr, svmp->vm_endpoint, src_region);

	m->m_lsys_vm_vmremap.ret_addr = (void *) vr->vaddr;
	return OK;
}

/*===========================================================================*
 *				do_get_phys		     		     *
 *===========================================================================*/
int do_get_phys(message *m)
{
	int r, n;
	struct vmproc *vmp;
	endpoint_t target;
	phys_bytes ret;
	vir_bytes addr;

	target = m->m_lc_vm_getphys.endpt;
	addr = (vir_bytes) m->m_lc_vm_getphys.addr;

	if ((r = vm_isokendpt(target, &n)) != OK)
		return EINVAL;

	vmp = vm_space(&vmproc[n]);

	r = map_get_phys(vmp, addr, &ret);

	m->m_lc_vm_getphys.ret_addr = (void *) ret;
	return r;
}

/*===========================================================================*
 *				do_get_refcount		     		     *
 *===========================================================================*/
int do_get_refcount(message *m)
{
	int r, n;
	struct vmproc *vmp;
	endpoint_t target;
	u8_t cnt;
	vir_bytes addr;

	target = m->m_lsys_vm_getref.endpt;
	addr = (vir_bytes) m->m_lsys_vm_getref.addr;

	if ((r = vm_isokendpt(target, &n)) != OK)
		return EINVAL;

	vmp = vm_space(&vmproc[n]);

	r = map_get_ref(vmp, addr, &cnt);

	m->m_lsys_vm_getref.retc = cnt;
	return r;
}

/*===========================================================================*
 *                             munmap_vm_lin                                 *
 *===========================================================================*/
int munmap_vm_lin(vir_bytes addr, size_t len)
{
	if(addr % VM_PAGE_SIZE) {
		printf("munmap_vm_lin: offset not page aligned\n");
		return EFAULT;
	}

	if(len % VM_PAGE_SIZE) {
		printf("munmap_vm_lin: len not page aligned\n");
		return EFAULT;
	}

	if(pt_writemap(NULL, &vmproc[VM_PROC_NR].vm_pt, addr, MAP_NONE, len, 0,
		WMF_OVERWRITE | WMF_FREE) != OK) {
		printf("munmap_vm_lin: pt_writemap failed\n");
		return EFAULT;
	}

	return OK;
}

/*===========================================================================*
 *                              do_munmap                                    *
 *===========================================================================*/
int do_munmap(message *m)
{
        int r, n;
        struct vmproc *vmp;
	struct vir_region *vr;
        vir_bytes addr, len;
	endpoint_t target = SELF;

	if(m->m_type == VM_UNMAP_PHYS) {
		target = m->m_lsys_vm_unmap_phys.ep;
	} else if(m->m_type == VM_SHM_UNMAP) {
		target = m->m_lc_vm_shm_unmap.forwhom;
	}

	if(target == SELF)
		target = m->m_source;

        if((r=vm_isokendpt(target, &n)) != OK) {
                panic("do_mmap: message from strange source: %d", m->m_source);
        }

        vmp = vm_space(&vmproc[n]);

	if(m->m_source == VM_PROC_NR) {
		/* VM munmap is a special case, the region we want to
		 * munmap may or may not be there in our data structures,
		 * depending on whether this is an updated VM instance or not.
		 */
		if(!region_search_root(&vmp->vm_regions_avl)) {
			munmap_vm_lin(addr, m->VMUM_LEN);
		}
		else if((vr = map_lookup(vmp, addr, NULL))) {
			if(map_unmap_region(vmp, vr, 0, m->VMUM_LEN) != OK) {
				printf("VM: self map_unmap_region failed\n");
			}
		}
		return SUSPEND;
	}

	if(m->m_type == VM_UNMAP_PHYS) {
		addr = (vir_bytes) m->m_lsys_vm_unmap_phys.vaddr;
	} else if(m->m_type == VM_SHM_UNMAP) {
		addr = (vir_bytes) m->m_lc_vm_shm_unmap.addr;
	} else	addr = (vir_bytes) m->VMUM_ADDR;

	if(addr % VM_PAGE_SIZE)
		return EFAULT;
 
	if(m->m_type == VM_UNMAP_PHYS || m->m_type == VM_SHM_UNMAP) {
		struct vir_region *vr;
	        if(!(vr = map_lookup(vmp, addr, NULL))) {
			printf("VM: unmap: address 0x%lx not found in %d\n",
	                       addr, target);
			sys_diagctl_stacktrace(target);
	                return EFAULT;
		}
		len = vr->length;
	} else len = roundup(m->VMUM_LEN, VM_PAGE_SIZE);

	return map_unmap_range(vmp, addr, len);
}


/*===========================================================================*
 *				do_mprotect				     *
 *===========================================================================*/
static int mprotect_may_write(struct vir_region *vr)
{

	return (vr->flags & (VR_WRITABLE | VR_MAYWRITE)) ||
	    vr->def_memtype == &mem_type_anon ||
	    vr->def_memtype == &mem_type_anon_contig;
}

/*
 * Change the protection of the pages from 'addr' to 'addr' + 'len' of the
 * caller: mprotect(2). Each region in the range gets the new protection. A
 * region that is only partly in the range is split first.
 */
int do_mprotect(message *m)
{
	struct vmproc *vmp;
	struct vir_region *vr, *vr1, *vr2;
	struct phys_region *pr;
	vir_bytes addr, len, limit, next, offset;
	u32_t vrflags;
	int n, r;

	if((r=vm_isokendpt(m->m_source, &n)) != OK)
		panic("do_mprotect: message from strange source: %d",
			m->m_source);
	vmp = vm_space(&vmproc[n]);

	addr = (vir_bytes) m->m_mmap.addr;
	len = roundup(m->m_mmap.len, VM_PAGE_SIZE);
	if(addr % VM_PAGE_SIZE)
		return EINVAL;
	if(len == 0)
		return OK;
	limit = addr + len;
	if(limit < addr)
		return ENOMEM;
	if(m->m_mmap.prot & ~(PROT_READ | PROT_WRITE | PROT_EXEC))
		return EINVAL;
	vrflags = prot_vrflags(m->m_mmap.prot);

	/* Check the whole range first: each page must be mapped, and each
	 * region must allow the protection. Then no change is made if the
	 * call fails.
	 */
	for(next = addr; next < limit; next = vr->vaddr + vr->length) {
		if(!(vr = map_lookup(vmp, next, NULL)))
			return ENOMEM;
		if((vrflags & VR_WRITABLE) && !mprotect_may_write(vr))
			return EACCES;
		if((vr->vaddr < addr || vr->vaddr + vr->length > limit) &&
		    !vr->def_memtype->ev_split)
			return ENOTSUP;
	}

	for(next = addr; next < limit; next = vr->vaddr + vr->length) {
		vr = map_lookup(vmp, next, NULL);
		assert(vr);

		/* Split off the part before and the part after the range. */
		if(vr->vaddr < addr) {
			if((r=split_region(vmp, vr, &vr1, &vr2,
			    addr - vr->vaddr)) != OK)
				return r;
			vr = vr2;
		}
		if(vr->vaddr + vr->length > limit) {
			if((r=split_region(vmp, vr, &vr1, &vr2,
			    limit - vr->vaddr)) != OK)
				return r;
			vr = vr1;
		}

		if(vr->flags & VR_WRITABLE)
			vr->flags |= VR_MAYWRITE;
		vr->flags &= ~(VR_WRITABLE | VR_NOACCESS);
		vr->flags |= vrflags;

		/* Write the page table entries of the pages that are in
		 * memory. A page that is not in memory gets its entry at its
		 * first page fault.
		 */
		for(offset = 0;
		    (pr = physblock_next(vr, &offset, vr->length)) != NULL;
		    offset += VM_PAGE_SIZE) {
			if((r=map_ph_writept(vmp, vr, pr)) != OK)
				return r;
		}
	}

	return OK;
}

/* The state of an msync(2) call with MS_SYNC, for its callback. */
struct msync_state {
	endpoint_t caller;
};
VFS_REQ_CHECK_STATE(struct msync_state);

static void msync_cont(struct vmproc *vmp, message *replymsg, void *cbarg,
	void *statearg)
{
	struct msync_state *state = statearg;
	message reply;

	memset(&reply, 0, sizeof(reply));
	reply.m_type = (replymsg->VMV_RESULT == OK) ? OK : EIO;

	/* The caller can be gone. */
	(void) ipc_send(state->caller, &reply);
}

/*===========================================================================*
 *				do_msync				     *
 *===========================================================================*/
int do_msync(message *m)
{
/* msync(2): poke the dirty pages of the shared file mappings in the range
 * again, so that the file systems write them back. With MS_SYNC, the reply
 * comes after the file systems have written their dirty blocks.
 */
	struct vmproc *vmp;
	struct vir_region *vr, *last_vr = NULL;
	struct msync_state state;
	vir_bytes addr, len, limit, next, start, end;
	int n, r, flags, requests = 0;

	if((r=vm_isokendpt(m->m_source, &n)) != OK)
		panic("do_msync: message from strange source: %d",
			m->m_source);
	vmp = vm_space(&vmproc[n]);

	addr = (vir_bytes) m->m_mmap.addr;
	len = roundup(m->m_mmap.len, VM_PAGE_SIZE);
	flags = m->m_mmap.flags;
	if(addr % VM_PAGE_SIZE)
		return EINVAL;
	limit = addr + len;
	if(limit < addr)
		return ENOMEM;

	/* Each page of the range must be mapped. */
	for(next = addr; next < limit; next = vr->vaddr + vr->length)
		if(!(vr = map_lookup(vmp, next, NULL)))
			return ENOMEM;

	/* MS_INVALIDATE has nothing to do: the mappings map the cache. */
	if(!(flags & (MS_SYNC | MS_ASYNC)) && (flags & MS_INVALIDATE))
		return OK;

	for(next = addr; next < limit; next = vr->vaddr + vr->length) {
		vr = map_lookup(vmp, next, NULL);
		assert(vr);
		start = MAX(addr, vr->vaddr) - vr->vaddr;
		end = MIN(limit, vr->vaddr + vr->length) - vr->vaddr;
		r = mappedfile_writeback(vr, start, end - start,
		    (flags & MS_SYNC) ? VMVFS_POKE_SYNC : 0, NULL, NULL, 0);
		if(r < 0)
			return r;
		if(r > 0) {
			requests += r;
			last_vr = vr;
		}
	}

	if(!(flags & MS_SYNC) || requests == 0)
		return OK;

	/* VFS handles the requests in order: a poke of no bytes after the
	 * others gives the reply when the file systems are done.
	 */
	state.caller = m->m_source;
	if(vfs_request(VMVFSREQ_FDPOKE, last_vr->param.file.fdref->fd, vmp,
	    0, 0, msync_cont, NULL, &state, sizeof(state)) != OK)
		return ENOMEM;
	return SUSPEND;
}
