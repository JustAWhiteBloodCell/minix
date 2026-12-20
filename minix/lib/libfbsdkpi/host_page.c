/*
 * The page functions of libfbsdkpi for a system service (vmpage.c). A
 * chunk of pages is a memory object of VM (vm_memobj_create(3)) that the
 * process maps. VM allocates its pages at once (VM_MEMOBJ_ALLOC), thus
 * they have physical addresses and do not move. The pages of a chunk can
 * go to other memory objects for mmap(2) (VM_MEMOBJ_LINK).
 *
 * The contiguous memory of contigmalloc(9) below a limit that mmap(2) does
 * not have (a DMA limit of 256 MB, for example) is an object that VM
 * allocates below the limit.
 */
#include <minix/drivers.h>
#include <minix/vm.h>
#include <sys/mman.h>
#include <errno.h>

#include "fbsdkpi_host.h"

#define PAGE_SIZE	4096UL

static int
page_error(int r)
{

	return r < 0 ? -r : r;
}

/* Map pages of an object into the process and touch them. */
static int
map_chunk(int obj, void *addr, unsigned long off, unsigned long npages,
    void **va)
{
	volatile char *p;
	unsigned long i;
	int r;

	if ((r = vm_memobj_map(obj, sef_self(), addr, npages * PAGE_SIZE, off,
	    PROT_READ | PROT_WRITE, MAP_SHARED | (addr ? MAP_FIXED : 0),
	    va)) != OK)
		return page_error(r);
	for (p = *va, i = 0; i < npages; i++)
		(void)p[i * PAGE_SIZE];
	return 0;
}

static int
page_chunk_alloc(unsigned long npages, int flags, int *obj, void **va,
    unsigned long long *pa)
{
	unsigned long i;
	int mflags = 0, r;

	if (flags & FBSDKPI_PAGE_CONTIG)
		mflags |= MAP_CONTIG;
	if (flags & FBSDKPI_PAGE_LOWER4G)
		mflags |= MAP_LOWER4G;
	if ((r = vm_memobj_create(npages * PAGE_SIZE, 0, obj)) != OK)
		return page_error(r);
	if ((r = vm_memobj_alloc(*obj, 0, npages * PAGE_SIZE, mflags,
	    0)) != OK ||
	    (r = map_chunk(*obj, NULL, 0, npages, va)) != 0) {
		vm_memobj_release(*obj);
		return page_error(r);
	}
	for (i = 0; i < npages; i++)
		if ((r = fbsdkpi_host_vtophys((char *)*va + i * PAGE_SIZE,
		    PAGE_SIZE, &pa[i])) != 0)
			panic("libfbsdkpi: a page of a chunk has no address");
	return 0;
}

static int
page_chunk_renew(int obj, void *va, unsigned long index,
    unsigned long long *pa)
{
	char *page = (char *)va + index * PAGE_SIZE;
	void *nva;
	int r;

	/* The mapping of the process keeps its page: map the new page. */
	if ((r = vm_memobj_alloc(obj, index * PAGE_SIZE, PAGE_SIZE, 0,
	    0)) != OK)
		return page_error(r);
	if (munmap(page, PAGE_SIZE) != 0 ||
	    map_chunk(obj, page, index * PAGE_SIZE, 1, &nva) != 0 ||
	    nva != page)
		panic("libfbsdkpi: cannot map a new page of a chunk");
	if (fbsdkpi_host_vtophys(page, PAGE_SIZE, pa) != 0)
		panic("libfbsdkpi: a page of a chunk has no address");
	return 0;
}

/* fbsdkpi_host_contig_pages: an object that only the mapping holds. */
static void *
page_contig(unsigned long size, unsigned long long high, int align64k)
{
	int mflags = MAP_CONTIG, obj;
	void *va;

	if (align64k)
		mflags |= MAP_ALIGNMENT_64KB;
	if (vm_memobj_create(size, 0, &obj) != OK)
		return NULL;
	if (vm_memobj_alloc(obj, 0, size, mflags, high) != OK ||
	    map_chunk(obj, NULL, 0, size / PAGE_SIZE, &va) != 0)
		va = NULL;
	vm_memobj_release(obj);
	return va;
}

static int
page_obj_create(unsigned long long size, int *obj)
{

	return page_error(vm_memobj_create(size, 0, obj));
}

static int
page_obj_resize(int obj, unsigned long long size)
{

	return page_error(vm_memobj_resize(obj, size));
}

static int
page_obj_link(int obj, unsigned long long off, int src,
    unsigned long long src_off, unsigned long len)
{

	return page_error(vm_memobj_link(obj, off, src, src_off, len));
}

static int
page_obj_setphys(int obj, unsigned long long off, unsigned long long pa,
    unsigned long len)
{

	return page_error(vm_memobj_setphys(obj, off, pa, len));
}

static void
page_obj_release(int obj)
{

	vm_memobj_release(obj);
}

static int
page_obj_pager(int obj)
{

	return page_error(vm_memobj_pager(obj, 1));
}

static int
page_obj_revoke(int obj, unsigned long long off, unsigned long len)
{

	return page_error(vm_memobj_revoke(obj, off, len));
}

static int
page_obj_faulted(int obj, unsigned long long off, int error)
{

	return page_error(vm_memobj_faulted(obj, off, error == 0 ? OK :
	    EFAULT));
}

static int
page_obj_maps(int obj, int *maps)
{

	return page_error(vm_memobj_maps(obj, maps));
}

static int
page_obj_cache(int obj, int mode)
{
	static const int modes[] = {
		[FBSDKPI_CACHE_WB] = MEMOBJ_CACHE_WB,
		[FBSDKPI_CACHE_WC] = MEMOBJ_CACHE_WC,
		[FBSDKPI_CACHE_UC] = MEMOBJ_CACHE_UC,
	};

	if (mode < 0 || mode >= (int)(sizeof(modes) / sizeof(modes[0])))
		return EINVAL;
	return page_error(vm_memobj_cache(obj, modes[mode]));
}

static unsigned long
page_free_pages(void)
{
	struct vm_stats_info vsi;

	if (vm_info_stats(&vsi) != OK)
		return 0;
	return vsi.vsi_free;
}

void
fbsdkpi_service_pages_init(void)
{

	fbsdkpi_host_contig_pages = page_contig;
	fbsdkpi_page_init(&fbsdkpi_service_pages);
}

static void *
page_kva_reserve(void *va, unsigned long size)
{
	void *p;

	p = mmap(va, size, PROT_NONE, MAP_ANON | MAP_PRIVATE |
	    (va != NULL ? MAP_FIXED : 0), -1, 0);
	return p == MAP_FAILED ? NULL : p;
}

static int
page_obj_map_at(int obj, void *va, unsigned long size)
{
	void *ret;
	int r;

	if ((r = vm_memobj_map(obj, sef_self(), va, size, 0,
	    PROT_READ | PROT_WRITE, MAP_SHARED | MAP_FIXED, &ret)) != OK)
		return page_error(r);
	return ret == va ? 0 : EFAULT;
}

static void
page_kva_release(void *va, unsigned long size)
{

	(void)munmap(va, size);
}

const struct fbsdkpi_page_host fbsdkpi_service_pages = {
	.chunk_alloc	= page_chunk_alloc,
	.chunk_renew	= page_chunk_renew,
	.obj_create	= page_obj_create,
	.obj_resize	= page_obj_resize,
	.obj_link	= page_obj_link,
	.obj_setphys	= page_obj_setphys,
	.obj_release	= page_obj_release,
	.obj_pager	= page_obj_pager,
	.obj_revoke	= page_obj_revoke,
	.obj_faulted	= page_obj_faulted,
	.obj_maps	= page_obj_maps,
	.obj_cache	= page_obj_cache,
	.phys_map	= fbsdkpi_host_map_phys_cache,
	.phys_unmap	= fbsdkpi_host_unmap_phys,
	.free_pages	= page_free_pages,
	.kva_reserve	= page_kva_reserve,
	.obj_map_at	= page_obj_map_at,
	.kva_release	= page_kva_release,
};
