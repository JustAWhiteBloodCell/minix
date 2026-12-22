/*
 * The boot page table of the kernel, and the list of free physical memory
 * before VM runs.
 *
 * The page table has four levels. It maps:
 *  - physical memory at the direct map (X86_64_DIRECT_MAP_BASE), with pages
 *    of 2 MB: the first 4 GB (with the device memory below 4 GB), and the
 *    memory above 4 GB up to the end of RAM;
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

/* The first 4 GB of the direct map have static page directories. The
 * boot page table of head.S maps only these 4 GB, so the page directories
 * for memory above 4 GB come from free memory below 4 GB.
 */
#define DIRECT_MAP_LOW_GB	4
#define DIRECT_MAP_MAX_GB	(X86_64_PHYS_MEM_MAX >> X86_64_VM_PDPT_SHIFT)
#define LOW_4G			(_X86_64_UL(1) << 32)

#define PTE_TABLE	(I386_VM_PRESENT | I386_VM_WRITE)
#define PTE_KERN_BIG	(I386_VM_PRESENT | I386_VM_WRITE | I386_VM_PS | \
			 I386_VM_GLOBAL)
#define PTE_USER	(I386_VM_PRESENT | I386_VM_WRITE | I386_VM_USER)

typedef u64_t pt_t[X86_64_VM_PT_ENTRIES];

static pt_t pml4 __aligned(I386_PAGE_SIZE);
static pt_t pdpt_direct __aligned(I386_PAGE_SIZE);
static pt_t pd_direct[DIRECT_MAP_LOW_GB] __aligned(I386_PAGE_SIZE);
/* The map of the frame buffer: it can start at the end of a GB. */
#define FB_WINDOW_GB	2
static pt_t pd_fb[FB_WINDOW_GB] __aligned(I386_PAGE_SIZE);
static void *framebuffer;
static pt_t pdpt_vmdirect __aligned(I386_PAGE_SIZE);
static pt_t pd_vmdirect[DIRECT_MAP_LOW_GB] __aligned(I386_PAGE_SIZE);

/* The end of RAM below 4 GB. The memory between it and 4 GB is for
 * devices.
 */
static phys_bytes mem_high_low;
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

        /* MINIX does not use memory above X86_64_PHYS_MEM_MAX. */
        if(addr >= X86_64_PHYS_MEM_MAX) return;
        if(addr + len > X86_64_PHYS_MEM_MAX)
                len = X86_64_PHYS_MEM_MAX - addr;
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
		if(highmark <= LOW_4G && highmark > mem_high_low)
			mem_high_low = highmark;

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
 * Take a page for a page table from the top of the highest free memory below
 * 4 GB. The boot page table maps this memory, and the page is not in the
 * low 1 MB, which the kernel needs for the SMP trampoline.
 */
static phys_bytes alloc_page_low(kinfo_t *cbi)
{
	multiboot_memory_map_t *mmap, *best = NULL;
	int m;

	assert(kernel_may_alloc);

	for(m = 0; m < cbi->mmap_size; m++) {
		mmap = &cbi->memmap[m];
		if(mmap->mm_length < I386_PAGE_SIZE) continue;
		if(mmap->mm_base_addr + mmap->mm_length > LOW_4G) continue;
		if(best == NULL || mmap->mm_base_addr > best->mm_base_addr)
			best = mmap;
	}
	if(best == NULL)
		panic("no free memory below 4 GB for the direct map");

	best->mm_length -= I386_PAGE_SIZE;
	cbi->kernel_allocated_bytes_dynamic += I386_PAGE_SIZE;
	return best->mm_base_addr + best->mm_length;
}

/*
 * Fill a direct map with pages of 2 MB, and put it in the PML4 entry of
 * 'base'. 'user' adds the USER bit at each level. 'pd' has the page
 * directories of the first 4 GB. The CPU does not cache the memory for
 * devices: the memory between the end of RAM below 4 GB and 4 GB, and the
 * memory above the end of RAM.
 */
static void fill_directmap(kinfo_t *cbi, pt_t *pd, pt_t pdpt, vir_bytes base,
	u64_t user)
{
	phys_bytes phys, pd_phys;
	u64_t flags, *dir;
	int gb, gb_end, i;

	assert(cbi->mem_high_phys);

	gb_end = howmany(cbi->mem_high_phys, (phys_bytes)1 << X86_64_VM_PDPT_SHIFT);
	if(gb_end < DIRECT_MAP_LOW_GB)
		gb_end = DIRECT_MAP_LOW_GB;
	assert(gb_end <= DIRECT_MAP_MAX_GB);

	memset(pdpt, 0, sizeof(pt_t));
	for(gb = 0; gb < gb_end; gb++) {
		if(gb < DIRECT_MAP_LOW_GB) {
			dir = pd[gb];
			pd_phys = vir2phys(dir);
		} else {
			pd_phys = alloc_page_low(cbi);
			dir = PHYS_TO_VIR(pd_phys);
		}
		for(i = 0; i < X86_64_VM_PT_ENTRIES; i++) {
			phys = ((phys_bytes)gb << X86_64_VM_PDPT_SHIFT) |
				((phys_bytes)i << X86_64_VM_PD_SHIFT);
			flags = PTE_KERN_BIG | user;
			if((phys >= mem_high_low && phys < LOW_4G) ||
			    phys >= cbi->mem_high_phys)
				flags |= I386_VM_PWT | I386_VM_PCD;
			if(user)
				flags &= ~I386_VM_GLOBAL;
			dir[i] = phys | flags;
		}
		pdpt[gb] = pd_phys | PTE_TABLE | user;
	}
	pml4[X86_64_VM_INDEX(base, X86_64_VM_PML4_SHIFT)] =
		vir2phys(pdpt) | PTE_TABLE | user;
}

/*
 * Map the frame buffer of the boot loader, which can be at any physical
 * address, in the last part of the direct map (above X86_64_PHYS_MEM_MAX).
 * The kernel draws a panic message on it (direct_fb.c), and cannot change page
 * tables at that time.
 */
static void map_framebuffer(const struct kinfo_fb *fb)
{
	phys_bytes phys;
	int i, part, first = X86_64_VM_PT_ENTRIES - FB_WINDOW_GB;

	assert(first >= DIRECT_MAP_MAX_GB);

	if(fb->addr == 0)
		return;

	phys = fb->addr & ~(((phys_bytes)1 << X86_64_VM_PDPT_SHIFT) - 1);
	for(part = 0; part < FB_WINDOW_GB; part++) {
		for(i = 0; i < X86_64_VM_PT_ENTRIES; i++) {
			pd_fb[part][i] = phys | PTE_KERN_BIG | I386_VM_PWT |
			    I386_VM_PCD;
			phys += (phys_bytes)1 << X86_64_VM_PD_SHIFT;
		}
		pdpt_direct[first + part] = vir2phys(pd_fb[part]) | PTE_TABLE;
	}
	framebuffer = PHYS_TO_VIR(((phys_bytes)first << X86_64_VM_PDPT_SHIFT) +
	    fb->addr % ((phys_bytes)1 << X86_64_VM_PDPT_SHIFT));
}

/* Give the address of the frame buffer in the kernel, or NULL. */
void *pg_framebuffer(void)
{
	return framebuffer;
}

void pg_directmap(kinfo_t *cbi)
{
	fill_directmap(cbi, pd_direct, pdpt_direct, X86_64_DIRECT_MAP_BASE, 0);
	map_framebuffer(&cbi->fb);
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
