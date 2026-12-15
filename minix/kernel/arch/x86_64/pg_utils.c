/*
 * The boot page table of the kernel, and the list of free physical memory
 * before VM runs.
 *
 * The page table has four levels. It maps:
 *  - physical memory at the direct map (X86_64_DIRECT_MAP_BASE), with pages
 *    of 2 MB;
 *  - the kernel image at the kernel base (X86_64_KERNEL_BASE);
 *  - in the lower half, the pages of VM (pg_map()).
 * VM gets this page table as its own (pg_info()).
 */

#include <minix/cpufeature.h>

#include <assert.h>
#include "kernel/kernel.h"
#include "arch_proto.h"

#include <string.h>

/* These are set/computed in kernel.lds. */
extern char _kern_vir_base, _kern_phys_base, _kern_size, _kern_offset;

/* The size of the direct map: the first 4 GB of physical memory. */
#define DIRECT_MAP_GB	4

#define PTE_TABLE	(I386_VM_PRESENT | I386_VM_WRITE)
#define PTE_KERN_BIG	(I386_VM_PRESENT | I386_VM_WRITE | I386_VM_PS | \
			 I386_VM_GLOBAL)
#define PTE_USER	(I386_VM_PRESENT | I386_VM_WRITE | I386_VM_USER)

typedef u64_t pt_t[X86_64_VM_PT_ENTRIES];

static pt_t pml4 __aligned(I386_PAGE_SIZE);
static pt_t pdpt_direct __aligned(I386_PAGE_SIZE);
static pt_t pd_direct[DIRECT_MAP_GB] __aligned(I386_PAGE_SIZE);
static pt_t pdpt_vmdirect __aligned(I386_PAGE_SIZE);
static pt_t pd_vmdirect[DIRECT_MAP_GB] __aligned(I386_PAGE_SIZE);
static pt_t pdpt_kern __aligned(I386_PAGE_SIZE);
static pt_t pd_kern __aligned(I386_PAGE_SIZE);

/* Tables for the pages of VM in the lower half. */
#define PG_PAGETABLES 16
static pt_t pagetables[PG_PAGETABLES] __aligned(I386_PAGE_SIZE);
static int pt_inuse;

void print_memmap(kinfo_t *cbi)
{
        int m;
        assert(cbi->mmap_size < MAXMEMMAP);
        for(m = 0; m < cbi->mmap_size; m++) {
		phys_bytes addr = cbi->memmap[m].mm_base_addr, endit = cbi->memmap[m].mm_base_addr + cbi->memmap[m].mm_length;
                printf("%08lx-%08lx ", (unsigned long)addr,
			(unsigned long)endit);
        }
        printf("\nsize %08lx\n", (unsigned long)cbi->mmap_size);
}

void cut_memmap(kinfo_t *cbi, phys_bytes start, phys_bytes end)
{
        int m;
        phys_bytes o;

        if((o=start % I386_PAGE_SIZE))
                start -= o;
        if((o=end % I386_PAGE_SIZE))
                end += I386_PAGE_SIZE - o;

	assert(kernel_may_alloc);

        for(m = 0; m < cbi->mmap_size; m++) {
                phys_bytes substart = start, subend = end;
                phys_bytes memaddr = cbi->memmap[m].mm_base_addr,
                        memend = cbi->memmap[m].mm_base_addr + cbi->memmap[m].mm_length;

                /* adjust cut range to be a subset of the free memory */
                if(substart < memaddr) substart = memaddr;
                if(subend > memend) subend = memend;
                if(substart >= subend) continue;

                /* if there is any overlap, forget this one and add
                 * 1-2 subranges back
                 */
                cbi->memmap[m].mm_base_addr = cbi->memmap[m].mm_length = 0;
                if(substart > memaddr)
                        add_memmap(cbi, memaddr, substart-memaddr);
                if(subend < memend)
                        add_memmap(cbi, subend, memend-subend);
        }
}

phys_bytes alloc_lowest(kinfo_t *cbi, phys_bytes len)
{
	/* Allocate the lowest physical page we have. */
	int m;
#define EMPTY ((phys_bytes)-1)
	phys_bytes lowest = EMPTY;
	assert(len > 0);
	len = roundup(len, I386_PAGE_SIZE);

	assert(kernel_may_alloc);

	for(m = 0; m < cbi->mmap_size; m++) {
		if(cbi->memmap[m].mm_length < len) continue;
		if(cbi->memmap[m].mm_base_addr < lowest) lowest = cbi->memmap[m].mm_base_addr;
	}
	assert(lowest != EMPTY);
	cut_memmap(cbi, lowest, len);
	cbi->kernel_allocated_bytes_dynamic += len;
	return lowest;
}

void add_memmap(kinfo_t *cbi, u64_t addr, u64_t len)
{
        int m;
#define LIMIT 0xFFFFF000
        /* Truncate available memory at 4GB as the rest of minix
         * currently can't deal with any bigger.
         */
        if(addr > LIMIT) return;
        if(addr + len > LIMIT) {
                len -= (addr + len - LIMIT);
        }
        assert(cbi->mmap_size < MAXMEMMAP);
        if(len == 0) return;
	addr = roundup(addr, I386_PAGE_SIZE);
	len = rounddown(len, I386_PAGE_SIZE);

	assert(kernel_may_alloc);

        for(m = 0; m < MAXMEMMAP; m++) {
		phys_bytes highmark;
                if(cbi->memmap[m].mm_length) continue;
                cbi->memmap[m].mm_base_addr = addr;
                cbi->memmap[m].mm_length = len;
                cbi->memmap[m].mm_type = MULTIBOOT_MEMORY_AVAILABLE;
                if(m >= cbi->mmap_size)
                        cbi->mmap_size = m+1;
		highmark = addr + len;
		if(highmark > cbi->mem_high_phys) {
			cbi->mem_high_phys = highmark;
		}

                return;
        }

        panic("no available memmap slot");
}

static u64_t *alloc_pagetable(phys_bytes *ph)
{
	u64_t *ret;

	if(pt_inuse >= PG_PAGETABLES) panic("no more pagetables");
	ret = pagetables[pt_inuse++];
	memset(ret, 0, sizeof(pt_t));
	*ph = vir2phys(ret);
	return ret;
}

static phys_bytes pg_alloc_page(kinfo_t *cbi)
{
	int m;
	multiboot_memory_map_t *mmap;

	assert(kernel_may_alloc);

	for(m = cbi->mmap_size-1; m >= 0; m--) {
		mmap = &cbi->memmap[m];
		if(!mmap->mm_length) continue;
		assert(mmap->mm_length > 0);
		assert(!(mmap->mm_length % I386_PAGE_SIZE));
		assert(!(mmap->mm_base_addr % I386_PAGE_SIZE));

		mmap->mm_length -= I386_PAGE_SIZE;

                cbi->kernel_allocated_bytes_dynamic += I386_PAGE_SIZE;

		return mmap->mm_base_addr + mmap->mm_length;
	}

	panic("can't find free memory");
}

void pg_clear(void)
{
	memset(pml4, 0, sizeof(pml4));
	pt_inuse = 0;
}

/*
 * Map the first DIRECT_MAP_GB of physical memory at the direct map. Memory
 * above the end of RAM is for devices: the CPU does not cache it.
 */
/*
 * Fill a direct map of DIRECT_MAP_GB with pages of 2 MB, and put it in
 * the PML4 entry of 'base'. 'user' adds the USER bit at each level.
 */
static void fill_directmap(kinfo_t *cbi, pt_t *pd, pt_t pdpt, vir_bytes base,
	u64_t user)
{
	phys_bytes phys;
	u64_t flags;
	int gb, i;

	assert(cbi->mem_high_phys);

	for(gb = 0; gb < DIRECT_MAP_GB; gb++) {
		for(i = 0; i < X86_64_VM_PT_ENTRIES; i++) {
			phys = ((phys_bytes)gb << X86_64_VM_PDPT_SHIFT) |
				((phys_bytes)i << X86_64_VM_PD_SHIFT);
			flags = PTE_KERN_BIG | user;
			if(phys >= cbi->mem_high_phys)
				flags |= I386_VM_PWT | I386_VM_PCD;
			if(user)
				flags &= ~I386_VM_GLOBAL;
			pd[gb][i] = phys | flags;
		}
		pdpt[gb] = vir2phys(pd[gb]) | PTE_TABLE | user;
	}
	pml4[X86_64_VM_INDEX(base, X86_64_VM_PML4_SHIFT)] =
		vir2phys(pdpt) | PTE_TABLE | user;
}

void pg_directmap(kinfo_t *cbi)
{
	fill_directmap(cbi, pd_direct, pdpt_direct, X86_64_DIRECT_MAP_BASE, 0);
}

/*
 * Give VM a direct map of physical memory in user space. The boot page
 * table becomes the page table of VM (pg_info()), so only VM has it.
 * VM reads and writes all page tables through this map.
 */
void pg_vmdirectmap(kinfo_t *cbi)
{
	fill_directmap(cbi, pd_vmdirect, pdpt_vmdirect, X86_64_VM_DMAP_BASE,
		I386_VM_USER);
}

/* Map the kernel image at the kernel base, with pages of 2 MB. */
void pg_mapkernel(void)
{
	vir_bytes vir = (vir_bytes) &_kern_vir_base;
	phys_bytes phys = (phys_bytes) &_kern_phys_base;
	phys_bytes end = phys + (phys_bytes) &_kern_size;

	assert(!(phys % X86_64_BIG_PAGE_SIZE));
	vir -= vir % X86_64_BIG_PAGE_SIZE;

	memset(pd_kern, 0, sizeof(pd_kern));
	memset(pdpt_kern, 0, sizeof(pdpt_kern));
	for(; phys < end; phys += X86_64_BIG_PAGE_SIZE,
	    vir += X86_64_BIG_PAGE_SIZE) {
		pd_kern[X86_64_VM_INDEX(vir, X86_64_VM_PD_SHIFT)] =
			phys | PTE_KERN_BIG;
	}
	pdpt_kern[X86_64_VM_INDEX(X86_64_KERNEL_BASE, X86_64_VM_PDPT_SHIFT)] =
		vir2phys(pd_kern) | PTE_TABLE;
	pml4[X86_64_VM_INDEX(X86_64_KERNEL_BASE, X86_64_VM_PML4_SHIFT)] =
		vir2phys(pdpt_kern) | PTE_TABLE;
}

phys_bytes pg_load(void)
{
	phys_bytes ph = vir2phys(pml4);
	write_cr3(ph);
	return ph;
}

phys_bytes pg_rounddown(phys_bytes b)
{
	return b - (b % I386_PAGE_SIZE);
}

/*
 * Get the table that the entry 'index' of 'table' points to. Make the table
 * if it does not exist.
 */
static u64_t *pg_next(u64_t *table, int index)
{
	phys_bytes ph;
	u64_t *next;

	if(!(table[index] & I386_VM_PRESENT)) {
		next = alloc_pagetable(&ph);
		table[index] = ph | PTE_USER;
		return next;
	}
	assert(!(table[index] & I386_VM_PS));
	return PHYS_TO_VIR(table[index] & X86_64_VM_ADDR_MASK);
}

/*
 * Map the pages [vaddr, vaddr_end) of the lower half to physical memory at
 * 'phys', or to new pages if phys is PG_ALLOCATEME.
 */
void pg_map(phys_bytes phys, vir_bytes vaddr, vir_bytes vaddr_end,
	kinfo_t *cbi)
{
	u64_t *pdpt, *pd, *pt;

	assert(kernel_may_alloc);

	if(phys == PG_ALLOCATEME) {
		assert(!(vaddr % I386_PAGE_SIZE));
	} else  {
		assert((vaddr % I386_PAGE_SIZE) == (phys % I386_PAGE_SIZE));
		vaddr = pg_rounddown(vaddr);
		phys = pg_rounddown(phys);
	}
	assert(vaddr_end <= X86_64_USER_TOP);

	while(vaddr < vaddr_end) {
		phys_bytes source = phys;
		if(phys == PG_ALLOCATEME)
			source = pg_alloc_page(cbi);
		assert(!(source % I386_PAGE_SIZE));

		pdpt = pg_next(pml4,
			X86_64_VM_INDEX(vaddr, X86_64_VM_PML4_SHIFT));
		pd = pg_next(pdpt, X86_64_VM_INDEX(vaddr, X86_64_VM_PDPT_SHIFT));
		pt = pg_next(pd, X86_64_VM_INDEX(vaddr, X86_64_VM_PD_SHIFT));
		pt[X86_64_VM_INDEX(vaddr, X86_64_VM_PT_SHIFT)] =
			(source & X86_64_VM_ADDR_MASK) | PTE_USER;

		vaddr += I386_PAGE_SIZE;
		if(phys != PG_ALLOCATEME)
			phys += I386_PAGE_SIZE;
	}
}

void pg_info(reg_t *root_ph, u64_t **root_v)
{
	*root_ph = vir2phys(pml4);
	*root_v = pml4;
}
