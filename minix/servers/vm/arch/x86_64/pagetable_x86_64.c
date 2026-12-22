/*
 * The page tables of x86_64: four levels (PML4, PDPT, PD, PT) of 512
 * entries of 8 bytes.
 *
 * VM has a direct map of physical memory in its own address space
 * (X86_64_VM_DMAP_BASE, see pg_vmdirectmap() in the kernel). VM reads and
 * writes all page tables through it, and the pages that VM allocates for
 * itself are in it. Thus VM does not map page tables into its address
 * space, and it needs no spare pages to break the recursion of the
 * two-level code (pagetable.c).
 *
 * The lower half of the PML4 (entries 0 to 255) is user space. The upper
 * half is the kernel: each page table gets the kernel entries of the boot
 * page table (pt_mapkernel()).
 */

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

#include <errno.h>
#include <stdlib.h>
#include <assert.h>
#include <string.h>
#include <stdio.h>

#include "proto.h"
#include "glo.h"
#include "util.h"
#include "vm.h"
#include "sanitycheck.h"
#include "vmthread.h"

#if CLICK_SIZE != VM_PAGE_SIZE
#error CLICK_SIZE must be page size.
#endif

#define ENTRIES		X86_64_VM_PT_ENTRIES
#define LEVELS		X86_64_VM_LEVELS
#define USER_ENTRIES	(ENTRIES / 2)	/* the lower half of the PML4 */
#define DMAP_ENTRY	X86_64_VM_INDEX(X86_64_VM_DMAP_BASE, X86_64_VM_PML4_SHIFT)

/* An entry that points to a table. The last level gives the protection. */
#define TABLE_FLAGS	(I386_VM_PRESENT | I386_VM_WRITE | I386_VM_USER)

/* The shift of the address bits of each level, from the root. */
static const int shift[LEVELS] = {
	X86_64_VM_PML4_SHIFT, X86_64_VM_PDPT_SHIFT, X86_64_VM_PD_SHIFT,
	X86_64_VM_PT_SHIFT
};

static int vm_self_pages;

/* Our process table entry. */
struct vmproc *vmprocess = &vmproc[VM_PROC_NR];

/* The kernel half of the PML4 of the boot page table. */
static uint64_t kern_pml4[ENTRIES - USER_ENTRIES];

/* The pages that the kernel maps into each process. */
#define MAX_KERNMAPPINGS 10
static struct {
	phys_bytes	phys_addr;	/* Physical addr. */
	phys_bytes	len;		/* Length in bytes. */
	vir_bytes	vir_addr;	/* Address in user space. */
	int		flags;
} kern_mappings[MAX_KERNMAPPINGS];
static int kernmappings = 0;

static uint64_t *table_of(uint64_t entry)
{
	return DMAP(entry & ARCH_VM_ADDR_MASK);
}

/*
 * Find the last-level entry (PTE) of 'v'. If a table on the way is
 * missing: with 'alloc', make it; else return NULL and set '*skip' to the
 * size of the address range that the missing table covers.
 */
static uint64_t *pt_entry(pt_t *pt, vir_bytes v, int alloc, vir_bytes *skip,
	int *err)
{
	uint64_t *t = pt->pt_dir, *e;
	phys_bytes ph;
	void *p;
	int level;

	assert(v < X86_64_USER_TOP);
	assert(!IS_DMAP(v));

	for (level = 0; level < LEVELS - 1; level++) {
		e = &t[X86_64_VM_INDEX(v, shift[level])];
		if (!(*e & I386_VM_PRESENT)) {
			if (!alloc) {
				if (skip)
					*skip = (vir_bytes) 1 << shift[level];
				return NULL;
			}
			if (!(p = vm_allocpage(&ph, VMP_PAGETABLE))) {
				if (err)
					*err = ENOMEM;
				return NULL;
			}
			memset(p, 0, VM_PAGE_SIZE);
			*e = ph | TABLE_FLAGS;
			pt->pt_tables++;
		}
		assert(!(*e & I386_VM_PS));
		t = table_of(*e);
	}
	return &t[X86_64_VM_INDEX(v, X86_64_VM_PT_SHIFT)];
}

/* The first address after the range of 'size' bytes that contains 'v'. */
static vir_bytes next_boundary(vir_bytes v, vir_bytes size)
{
	return (v | (size - 1)) + 1;
}

#if SANITYCHECKS
void pt_sanitycheck(pt_t *pt, const char *file, int line)
{
	int slot;

	MYASSERT(pt);
	MYASSERT(pt->pt_dir);
	MYASSERT(pt->pt_dir_phys);

	for(slot = 0; slot < ELEMENTS(vmproc); slot++) {
		if(pt == &vmproc[slot].vm_pt)
			break;
	}

	if(slot >= ELEMENTS(vmproc)) {
		panic("pt_sanitycheck: passed pt not in any proc");
	}

	MYASSERT(usedpages_add(pt->pt_dir_phys, VM_PAGE_SIZE) == OK);
}
#endif

void pt_assert(pt_t *pt)
{
	char dir[VM_PAGE_SIZE];

	pt_clearmapcache();
	if((sys_vmctl(SELF, VMCTL_FLUSHTLB, 0)) != OK)
		panic("VMCTL_FLUSHTLB failed");
	sys_physcopy(NONE, pt->pt_dir_phys, SELF, (vir_bytes) dir, sizeof(dir),
		0);
	assert(!memcmp(dir, pt->pt_dir, sizeof(dir)));
}

/*===========================================================================*
 *		Memory of VM itself: pages in the direct map		     *
 *===========================================================================*/

void *vm_allocpages(phys_bytes *phys, int reason, int pages)
{
	phys_bytes newpage;

	assert(reason >= 0 && reason < VMP_CATEGORIES);
	assert(pages > 0);

	/* VM is trusted: the memory is not cleared. */
	if((newpage = alloc_mem(pages, 0)) == NO_MEM) {
		printf("VM: vm_allocpages: alloc_mem failed\n");
		return NULL;
	}
	*phys = CLICK2ABS(newpage);
	(void) VM_COUNT_ADD(vm_self_pages, pages);
	return DMAP(*phys);
}

void *vm_allocpage(phys_bytes *phys, int reason)
{
	return vm_allocpages(phys, reason, 1);
}

void vm_freepages(vir_bytes vir, int pages)
{
	assert(!(vir % VM_PAGE_SIZE));

	if(!IS_DMAP(vir)) {
		printf("VM: not freeing static page\n");
		return;
	}
	free_mem(ABS2CLICK(DMAP_PHYS(vir)), pages);
	(void) VM_COUNT_ADD(vm_self_pages, -pages);
}

void *vm_mappages(phys_bytes p, int pages)
{
	assert(pages > 0);
	return DMAP(p);
}

/*
 * Mark a page of VM read-only (MEMPROTECT). The direct map uses pages of
 * 2 MB, so VM cannot protect one page of it: the function does nothing.
 */
void vm_pagelock(void *vir, int lockflag)
{
	assert(!((vir_bytes) vir % VM_PAGE_SIZE));
}

int vm_addrok(void *vir, int writeflag)
{
	uint64_t *e;

	if(IS_DMAP(vir))
		return 1;
	e = pt_entry(&vmprocess->vm_pt, (vir_bytes) vir, 0, NULL, NULL);
	if(!e || !(*e & I386_VM_PRESENT)) {
		printf("addr not ok: %p is not mapped\n", vir);
		return 0;
	}
	if(writeflag && !(*e & I386_VM_WRITE)) {
		printf("addr not ok: %p is not writable\n", vir);
		return 0;
	}
	return 1;
}

int get_vm_self_pages(void) { return vm_self_pages; }

/*===========================================================================*
 *				Page tables				     *
 *===========================================================================*/

int pt_ptalloc_in_range(pt_t *pt, vir_bytes start, vir_bytes end,
	u32_t flags, int verify)
{
/* Make all the page tables of the range [start, end). */
	vir_bytes v;
	int err = OK;

	assert(!(flags & ~(PTF_ALLFLAGS)));

	for(v = start; v < end && v >= start;
	    v = next_boundary(v, (vir_bytes) 1 << X86_64_VM_PD_SHIFT)) {
		if(pt_entry(pt, v, !verify, NULL, &err))
			continue;
		if(verify) {
			printf("pt_ptalloc_in_range: no page table for 0x%lx\n",
				v);
			return EFAULT;
		}
		return err;
	}
	return OK;
}

static int pt_writemap_entries(pt_t *pt, vir_bytes v, phys_bytes physaddr,
	size_t bytes, u32_t flags, u32_t writemapflags);

/* The bits of an entry that the CPU sets. */
#define CPU_BITS	((uint64_t) (I386_VM_ACC | I386_VM_DIRTY))

#ifdef CONFIG_SMP
/*
 * Before a change of an entry that a TLB can have, stop the processes of the
 * address space until VM waits for the next message (see pt_inhibit() in
 * utility.c). VM does not have to stop a process that ends, that it stopped
 * before, or that does not run yet.
 */
static int pt_must_inhibit(struct vmproc *vmp)
{
	return vmp && vmp->vm_endpoint != NONE &&
	    vmp->vm_endpoint != VM_PROC_NR &&
	    !(vmp->vm_flags & (VMF_EXITING | VMF_INHIBITED));
}

/* Return 1 if the mapping changes an entry that is present. Only such an
 * entry can be in a TLB: x86 does not keep entries that are not present.
 * The CPU writes an entry in one 64-bit write, thus a process that runs on
 * a different CPU sees the old entry (and then VM finds its page fault
 * resolved) or the new entry.
 */
static int pt_changes_present(pt_t *pt, vir_bytes v, phys_bytes physaddr,
	size_t bytes, u32_t flags, u32_t writemapflags)
{
	vir_bytes end = v + bytes, skip;
	uint64_t *e, entry;

	while (v < end) {
		if (!(e = pt_entry(pt, v, 0, &skip, NULL))) {
			/* No page table: no entry of the range in it is
			 * present.
			 */
			skip = next_boundary(v, skip) - v;
			if (physaddr != MAP_NONE)
				physaddr += skip;
			v += skip;
			continue;
		}
		if (*e & I386_VM_PRESENT) {
			if (writemapflags & (WMF_WRITEFLAGSONLY | WMF_FREE))
				return 1;
			entry = (physaddr & ARCH_VM_ADDR_MASK) | flags;
			if ((*e & ~CPU_BITS) != entry)
				return 1;
		}
		if (physaddr != MAP_NONE)
			physaddr += VM_PAGE_SIZE;
		v += VM_PAGE_SIZE;
	}
	return 0;
}
#endif

/*
 * Write the mapping of one page into the page table of vmp, with one walk of
 * the table. fork(2) does this for each page of the parent and of the child.
 */
static int pt_writepage(struct vmproc *vmp, pt_t *pt, vir_bytes v,
	phys_bytes physaddr, u32_t flags)
{
	uint64_t *e, entry = 0;
	int r = OK;

	if (physaddr != MAP_NONE)
		entry = (physaddr & ARCH_VM_ADDR_MASK) | flags;
	if (!(e = pt_entry(pt, v, entry != 0, NULL, &r)))
		return r;	/* OK: there is no mapping to clear */
	if ((*e & ~CPU_BITS) == entry)
		return OK;
#ifdef CONFIG_SMP
	if ((*e & I386_VM_PRESENT) && pt_must_inhibit(vmp))
		pt_inhibit(vmp);
#endif
	*e = entry;
	return OK;
}

/*
 * Clear the mappings of [v, v + bytes). The range can be a large region with few
 * pages: this function makes no page tables, and skips the missing ones.
 */
static void pt_clear(struct vmproc *vmp, pt_t *pt, vir_bytes v, size_t bytes)
{
	vir_bytes end = v + bytes, skip;
	uint64_t *e;

	while (v < end) {
		if (!(e = pt_entry(pt, v, 0, &skip, NULL))) {
			v = next_boundary(v, skip);
			continue;
		}
#ifdef CONFIG_SMP
		if ((*e & I386_VM_PRESENT) && pt_must_inhibit(vmp))
			pt_inhibit(vmp);
#endif
		*e = 0;
		v += VM_PAGE_SIZE;
	}
}

int pt_writemap(struct vmproc * vmp, pt_t *pt, vir_bytes v,
	phys_bytes physaddr, size_t bytes, u32_t flags, u32_t writemapflags)
{
/* Write a mapping into the page table of vmp. */
	assert(!(v % VM_PAGE_SIZE));
	assert(!(flags & ~(PTF_ALLFLAGS)));

	/* MAP_NONE clears the mapping: without PRESENT, the rest of the
	 * entry has no meaning.
	 */
	assert(physaddr == MAP_NONE || (flags & ARCH_VM_PTE_PRESENT));
	assert(physaddr != MAP_NONE || !flags);

	if (bytes == VM_PAGE_SIZE && !(writemapflags & ~WMF_OVERWRITE))
		return pt_writepage(vmp, pt, v, physaddr, flags);
	if (physaddr == MAP_NONE && !(writemapflags & ~WMF_OVERWRITE)) {
		pt_clear(vmp, pt, v, bytes);
		return OK;
	}
#ifdef CONFIG_SMP
	if (pt_must_inhibit(vmp) && !(writemapflags & WMF_VERIFY) &&
	    pt_changes_present(pt, v, physaddr, bytes, flags, writemapflags))
		pt_inhibit(vmp);
#endif
	return pt_writemap_entries(pt, v, physaddr, bytes, flags, writemapflags);
}

static int pt_writemap_entries(pt_t *pt, vir_bytes v, phys_bytes physaddr,
	size_t bytes, u32_t flags, u32_t writemapflags)
{
/* Write a mapping into the page table. Make the page tables first, so that
 * a failure does not leave a part of the mapping.
 */
	int verify = !!(writemapflags & WMF_VERIFY);
	size_t p, pages;
	uint64_t *e, entry, found;
	int r;

	assert(!(bytes % VM_PAGE_SIZE));

	pages = bytes / VM_PAGE_SIZE;

	if((r = pt_ptalloc_in_range(pt, v, v + bytes, flags, verify)) != OK) {
		printf("VM: writemap: pt_ptalloc_in_range failed\n");
		return r;
	}

	for(p = 0; p < pages; p++, v += VM_PAGE_SIZE) {
		e = pt_entry(pt, v, 0, NULL, NULL);
		assert(e);

		if(writemapflags & (WMF_WRITEFLAGSONLY|WMF_FREE))
			physaddr = *e & ARCH_VM_ADDR_MASK;

		if(writemapflags & WMF_FREE)
			free_mem(ABS2CLICK(physaddr), 1);

		entry = (physaddr & ARCH_VM_ADDR_MASK) | flags;

		if(verify) {
			found = *e & ~CPU_BITS;
			/* If we expect a writable page, allow a read-only one. */
			if(entry & ARCH_VM_PTE_RW)
				found |= ARCH_VM_PTE_RW;
			if(found != entry) {
				printf("pt_writemap: mismatch at 0x%lx: found "
					"0x%llx, wanted 0x%llx\n", v,
					(unsigned long long) *e,
					(unsigned long long) entry);
				return EFAULT;
			}
		} else {
			*e = entry;
		}

		if(physaddr != MAP_NONE)
			physaddr += VM_PAGE_SIZE;
	}

	return OK;
}

int pt_checkrange(pt_t *pt, vir_bytes v, size_t bytes, int write)
{
	size_t p;
	uint64_t *e;

	assert(!(bytes % VM_PAGE_SIZE));

	for(p = 0; p < bytes / VM_PAGE_SIZE; p++, v += VM_PAGE_SIZE) {
		e = pt_entry(pt, v, 0, NULL, NULL);
		if(!e || !(*e & I386_VM_PRESENT))
			return EFAULT;
		if(write && !(*e & I386_VM_WRITE))
			return EFAULT;
	}
	return OK;
}

int pt_writable(struct vmproc *vmp, vir_bytes v)
{
	uint64_t *e;

	assert(!(v % VM_PAGE_SIZE));
	e = pt_entry(&vmp->vm_pt, v, 0, NULL, NULL);
	assert(e);
	return (*e & PTF_WRITE) ? 1 : 0;
}

int pt_map_in_range(struct vmproc *src_vmp, struct vmproc *dst_vmp,
	vir_bytes start, vir_bytes end)
{
/* Copy the mappings of [start, end] from the source to the destination.
 * The destination has the page tables (pt_ptalloc_in_range()).
 */
	pt_t *pt = &src_vmp->vm_pt, *dst_pt = &dst_vmp->vm_pt;
	vir_bytes v, skip;
	uint64_t *e, *de;

	end = end ? end : VM_DATATOP;
	assert(start % VM_PAGE_SIZE == 0);
	assert(end % VM_PAGE_SIZE == 0);
	assert(start <= end);

	for(v = start; v <= end && v >= start; ) {
		if(!(e = pt_entry(pt, v, 0, &skip, NULL))) {
			v = next_boundary(v, skip);
			continue;
		}
		if(*e & I386_VM_PRESENT) {
			de = pt_entry(dst_pt, v, 0, NULL, NULL);
			assert(de);
			*de = *e;
		}
		v += VM_PAGE_SIZE;
	}
	return OK;
}

/*
 * Make the page tables of 'src_vmp' visible to 'dst_vmp' (a new instance
 * of VM in a live update): give it the direct map of VM.
 */
int pt_ptmap(struct vmproc *src_vmp, struct vmproc *dst_vmp)
{
	dst_vmp->vm_pt.pt_dir[DMAP_ENTRY] = src_vmp->vm_pt.pt_dir[DMAP_ENTRY];
	return OK;
}

void pt_clearmapcache(void)
{
	/* The kernel of x86_64 has no temporary mappings: it reaches memory
	 * through its direct map. There is no cache to clear.
	 */
}

int pt_new(pt_t *pt)
{
/* Make an empty page table with the kernel mappings. A process slot keeps
 * its PML4 page.
 */
	phys_bytes phys;

	if(!pt->pt_dir) {
		if(!(pt->pt_dir = vm_allocpage(&phys, VMP_PAGEDIR)))
			return ENOMEM;
		pt->pt_dir_phys = phys;
	}
	memset(pt->pt_dir, 0, VM_PAGE_SIZE);

	return pt_mapkernel(pt);
}

/* Free the tables that the table 't' of 'level' (0: the PML4) points to. */
static void free_tables(uint64_t *t, int level)
{
	int i;

	for(i = 0; i < ENTRIES; i++) {
		if(!(t[i] & I386_VM_PRESENT))
			continue;
		if(level + 1 < LEVELS - 1)
			free_tables(table_of(t[i]), level + 1);
		vm_freepages((vir_bytes) table_of(t[i]), 1);
		t[i] = 0;
	}
}

void pt_free(pt_t *pt)
{
/* Free the page tables of user space. The PML4 stays with the slot. */
	int i;

	for(i = 0; i < USER_ENTRIES; i++) {
		if(!(pt->pt_dir[i] & I386_VM_PRESENT) || i == DMAP_ENTRY)
			continue;
		free_tables(table_of(pt->pt_dir[i]), 1);
		vm_freepages((vir_bytes) table_of(pt->pt_dir[i]), 1);
		pt->pt_dir[i] = 0;
	}
	pt->pt_tables = 0;
}

int pt_mapkernel(pt_t *pt)
{
/* Put the kernel half and the pages that the kernel maps into each
 * process into the page table.
 */
	int i, r;

	memcpy(&pt->pt_dir[USER_ENTRIES], kern_pml4, sizeof(kern_pml4));

	for(i = 0; i < kernmappings; i++) {
		if((r = pt_writemap(NULL, pt, kern_mappings[i].vir_addr,
		    kern_mappings[i].phys_addr, kern_mappings[i].len,
		    kern_mappings[i].flags, 0)) != OK)
			return r;
	}
	return OK;
}

int pt_bind(pt_t *pt, struct vmproc *who)
{
	assert(who);
	assert(who->vm_flags & VMF_INUSE);
	assert(pt);
	assert(!(pt->pt_dir_phys % VM_PAGE_SIZE));

	/* The kernel lets the process run when it sets the page table root.
	 * Thus end the stops of pt_writemap() first.
	 */
	pt_inhibit_clear();

	/* Tell kernel about new page table root. */
	return sys_vmctl_set_addrspace(who->vm_endpoint, pt->pt_dir_phys,
		pt->pt_dir);
}

/* Get the pages that the kernel maps into each process, and give each one
 * an address above the data of the user.
 */
static void get_kern_mappings(void)
{
	phys_bytes addr, len;
	vir_bytes vir = X86_64_KERNMAP_BASE;
	int flags, i;

	for(i = 0; sys_vmctl_get_mapping(i, &addr, &len, &flags) == OK; i++) {
		if(i >= MAX_KERNMAPPINGS)
			panic("VM: too many kernel mappings: %d", i);
		if(addr % VM_PAGE_SIZE)
			panic("VM: addr unaligned: 0x%lx", addr);
		if(len % VM_PAGE_SIZE)
			panic("VM: len unaligned: 0x%lx", len);

		kern_mappings[i].phys_addr = addr;
		kern_mappings[i].len = len;
		kern_mappings[i].vir_addr = vir;
		kern_mappings[i].flags = ARCH_VM_PTE_PRESENT;
		if(flags & VMMF_UNCACHED)
			kern_mappings[i].flags |= PTF_NOCACHE;
		if(flags & VMMF_USER)
			kern_mappings[i].flags |= ARCH_VM_PTE_USER;
		if(flags & VMMF_WRITE)
			kern_mappings[i].flags |= ARCH_VM_PTE_RW;
		if(flags & VMMF_GLO)
			kern_mappings[i].flags |= PTF_GLOBAL;

		if(sys_vmctl_reply_mapping(i, vir) != OK)
			panic("VM: reply failed");
		vir += len;
		kernmappings++;
	}
	assert(vir <= X86_64_VM_DMAP_BASE);
}

void pt_init(void)
{
/* The page table that the kernel made for VM becomes the page table of
 * VM. VM reaches it through the direct map that the kernel put in it.
 */
	pt_t *pt = &vmprocess->vm_pt;
	phys_bytes cr3;

	if(sys_vmctl_get_pdbr(SELF, &cr3) != OK)
		panic("VM: sys_vmctl_get_pdbr failed");
	pt->pt_dir_phys = cr3;
	pt->pt_dir = DMAP(cr3);
	if(!(pt->pt_dir[DMAP_ENTRY] & I386_VM_PRESENT))
		panic("VM: the kernel did not give VM a direct map");

	memcpy(kern_pml4, &pt->pt_dir[USER_ENTRIES], sizeof(kern_pml4));

	get_kern_mappings();
	if(pt_mapkernel(pt) != OK)
		panic("VM: pt_mapkernel failed");

	assert(vmproc[VM_PROC_NR].vm_endpoint == VM_PROC_NR);
	if(pt_bind(pt, vmprocess) != OK)
		panic("VM: pt_bind failed");

	if((sys_vmctl(SELF, VMCTL_FLUSHTLB, 0)) != OK)
		panic("VMCTL_FLUSHTLB failed");
}
