/*
 * bus_dma(9) of libfbsdkpi: the DMA back end ("bus_dma_bounce_impl") that
 * the FreeBSD files x86/x86/busdma_machdep.c and kern/subr_bus_dma.c call.
 *
 * Addresses: there is no IOMMU, thus a bus address is a physical address.
 * The host part gives the physical address of a virtual address in the
 * process (fbsdkpi_host_vtophys), and physically contiguous memory below
 * an address (fbsdkpi_host_dma_alloc).
 *
 * Bounce buffers: when a part of a buffer does not agree with the tag (it
 * is above the lowaddr of the tag, or it is not aligned), the map uses a
 * part of its bounce buffer for it. bus_dmamap_sync() copies the data
 * between the buffer and the bounce buffer: PREWRITE to the bounce
 * buffer, POSTREAD from it. The map allocates its bounce buffer when it
 * first needs it. A load does not wait for bounce memory: it gives ENOMEM.
 *
 * Limits: a physical address that needs a bounce buffer
 * (bus_dmamap_load_phys) gives EFBIG.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/bus.h>
#include <sys/kernel.h>
#include <sys/lock.h>
#include <sys/malloc.h>
#include <sys/memdesc.h>
#include <sys/mutex.h>

#include <vm/vm.h>
#include <vm/vm_phys.h>
#include <vm/pmap.h>

#include <machine/bus.h>
#include <x86/include/busdma_impl.h>

#include "fbsdkpi_host.h"

struct bus_dma_tag {
	struct bus_dma_tag_common common;
	int		map_count;
};

/* A part of a buffer that the map copies to and from the bounce buffer. */
struct bounce_part {
	void		*buf;		/* the part of the buffer */
	void		*bounce;	/* its copy in the bounce buffer */
	bus_size_t	 len;
};

struct bus_dmamap {
	bus_dma_segment_t *segs;	/* nsegments of the tag */
	/* The bounce buffer. */
	char		*bounce_va;
	bus_addr_t	 bounce_pa;
	bus_size_t	 bounce_size;
	bus_size_t	 bounce_used;
	struct bounce_part *parts;
	int		 nparts, maxparts;
	/* The memory of bus_dmamem_alloc(), or NULL. */
	char		*mem_va;
	bus_addr_t	 mem_pa;
	bus_size_t	 mem_size;
};

static MALLOC_DEFINE(M_FBSDKPI_DMA, "fbsdkpi_dma", "bus_dma of libfbsdkpi");

/* The number of pages that a buffer of 'size' bytes can touch. */
static u_int
max_pages(bus_size_t size)
{

	return howmany(size, PAGE_SIZE) + 1;
}

static bool
must_bounce(struct bus_dma_tag *dmat, bus_addr_t pa, bus_size_t len)
{
	struct bus_dma_tag_common *tc = &dmat->common;

	if (pa + len - 1 > tc->lowaddr)
		return true;
	return tc->alignment > 1 && (pa & (tc->alignment - 1)) != 0;
}

/*
 * Get contiguous memory for DMA below the lowaddr of the tag, aligned to
 * 'align'.
 */
static void *
dma_alloc(struct bus_dma_tag *dmat, bus_size_t size, bus_size_t align,
    bus_addr_t *pa)
{
	void *va;
	unsigned long long p;

	va = fbsdkpi_host_dma_alloc(size, dmat->common.lowaddr, align, &p);
	if (va == NULL)
		return NULL;
	if (p + size - 1 > dmat->common.lowaddr || (p & (align - 1)) != 0) {
		fbsdkpi_host_dma_free(va, size);
		return NULL;
	}
	*pa = p;
	return va;
}

static int
fbsdkpi_tag_create(bus_dma_tag_t parent, bus_size_t alignment,
    bus_addr_t boundary, bus_addr_t lowaddr, bus_addr_t highaddr,
    bus_size_t maxsize, int nsegments, bus_size_t maxsegsz, int flags,
    bus_dma_lock_t *lockfunc, void *lockfuncarg, bus_dma_tag_t *dmat)
{
	struct bus_dma_tag *newtag;
	int error;

	if (alignment == 0)
		alignment = 1;
	if (!powerof2(alignment) || (boundary != 0 && !powerof2(boundary)) ||
	    nsegments <= 0)
		return EINVAL;
	error = common_bus_dma_tag_create(parent != NULL ? &parent->common :
	    NULL, alignment, boundary, lowaddr, highaddr, maxsize, nsegments,
	    maxsegsz, flags, lockfunc, lockfuncarg, sizeof(struct bus_dma_tag),
	    (void **)&newtag);
	if (error != 0)
		return error;
	*dmat = newtag;
	return 0;
}

static int
fbsdkpi_tag_destroy(bus_dma_tag_t dmat)
{

	if (dmat == NULL)
		return 0;
	if (dmat->map_count != 0)
		return EBUSY;
	free(dmat, M_DEVBUF);
	return 0;
}

static int
fbsdkpi_tag_set_domain(bus_dma_tag_t dmat)
{

	return 0;
}

static bool
fbsdkpi_id_mapped(bus_dma_tag_t dmat, vm_paddr_t buf, bus_size_t buflen)
{

	return !must_bounce(dmat, buf, buflen);
}

static int
fbsdkpi_map_create(bus_dma_tag_t dmat, int flags, bus_dmamap_t *mapp)
{
	struct bus_dmamap *map;

	map = malloc(sizeof(*map), M_FBSDKPI_DMA, M_NOWAIT | M_ZERO);
	if (map == NULL)
		return ENOMEM;
	map->segs = malloc(sizeof(*map->segs) * dmat->common.nsegments,
	    M_FBSDKPI_DMA, M_NOWAIT | M_ZERO);
	if (map->segs == NULL) {
		free(map, M_FBSDKPI_DMA);
		return ENOMEM;
	}
	dmat->map_count++;
	*mapp = map;
	return 0;
}

static int
fbsdkpi_map_destroy(bus_dma_tag_t dmat, bus_dmamap_t map)
{

	if (map == NULL)
		return 0;
	if (map->nparts != 0)
		return EBUSY;
	if (map->bounce_va != NULL)
		fbsdkpi_host_dma_free(map->bounce_va, map->bounce_size);
	free(map->parts, M_FBSDKPI_DMA);
	free(map->segs, M_FBSDKPI_DMA);
	free(map, M_FBSDKPI_DMA);
	dmat->map_count--;
	return 0;
}

static int
fbsdkpi_mem_alloc(bus_dma_tag_t dmat, void **vaddr, int flags,
    bus_dmamap_t *mapp)
{
	struct bus_dmamap *map;
	bus_size_t size, align;
	int error;

	if ((error = fbsdkpi_map_create(dmat, flags, &map)) != 0)
		return error;
	size = round_page(dmat->common.maxsize);
	align = MAX(dmat->common.alignment, PAGE_SIZE);
	map->mem_va = dma_alloc(dmat, size, align, &map->mem_pa);
	if (map->mem_va == NULL) {
		fbsdkpi_map_destroy(dmat, map);
		return ENOMEM;
	}
	map->mem_size = size;
	if (flags & BUS_DMA_ZERO)
		memset(map->mem_va, 0, size);
	*vaddr = map->mem_va;
	*mapp = map;
	return 0;
}

static void
fbsdkpi_mem_free(bus_dma_tag_t dmat, void *vaddr, bus_dmamap_t map)
{

	KASSERT(map->mem_va == vaddr, ("bus_dmamem_free: other memory"));
	fbsdkpi_host_dma_free(map->mem_va, map->mem_size);
	map->mem_va = NULL;
	fbsdkpi_map_destroy(dmat, map);
}

/*
 * Add a segment to the map, with the boundary and the maximum segment
 * size of the tag. Join it to the last segment if possible. *segp is the
 * index of the last segment (-1 at the start).
 */
static int
add_segment(bus_dma_tag_t dmat, bus_dmamap_t map, bus_addr_t pa,
    bus_size_t len, bus_dma_segment_t *segs, int *segp)
{
	struct bus_dma_tag_common *tc = &dmat->common;
	bus_addr_t bmask;
	bus_size_t n;
	int seg;

	if (segs == NULL)
		segs = map->segs;
	while (len > 0) {
		n = len;
		if (tc->boundary != 0) {
			bmask = ~(tc->boundary - 1);
			n = MIN(n, tc->boundary - (pa & ~bmask));
		}
		seg = *segp;
		if (seg >= 0 && segs[seg].ds_addr + segs[seg].ds_len == pa &&
		    segs[seg].ds_len + n <= tc->maxsegsz &&
		    (tc->boundary == 0 || (segs[seg].ds_addr & ~(tc->boundary -
		    1)) == (pa & ~(tc->boundary - 1)))) {
			segs[seg].ds_len += n;
		} else {
			n = MIN(n, tc->maxsegsz);
			if (++seg >= (int)tc->nsegments)
				return EFBIG;
			segs[seg].ds_addr = pa;
			segs[seg].ds_len = n;
			*segp = seg;
		}
		pa += n;
		len -= n;
	}
	return 0;
}

/* Give a part of the bounce buffer for 'len' bytes at 'buf'. */
static int
add_bounce(bus_dma_tag_t dmat, bus_dmamap_t map, void *buf, bus_size_t len,
    bus_addr_t *pa)
{
	struct bus_dma_tag_common *tc = &dmat->common;
	bus_size_t align, off;

	align = MAX(tc->alignment, 1);
	if (map->bounce_va == NULL) {
		map->bounce_size = round_page(max_pages(tc->maxsize) *
		    roundup2(PAGE_SIZE, align));
		map->bounce_va = dma_alloc(dmat, map->bounce_size,
		    MAX(align, PAGE_SIZE), &map->bounce_pa);
		map->maxparts = max_pages(tc->maxsize);
		map->parts = malloc(sizeof(*map->parts) * map->maxparts,
		    M_FBSDKPI_DMA, M_NOWAIT);
		if (map->bounce_va == NULL || map->parts == NULL) {
			if (map->bounce_va != NULL)
				fbsdkpi_host_dma_free(map->bounce_va,
				    map->bounce_size);
			map->bounce_va = NULL;
			free(map->parts, M_FBSDKPI_DMA);
			map->parts = NULL;
			return ENOMEM;
		}
	}
	off = roundup2(map->bounce_used, align);
	if (off + len > map->bounce_size || map->nparts == map->maxparts)
		return ENOMEM;
	map->parts[map->nparts].buf = buf;
	map->parts[map->nparts].bounce = map->bounce_va + off;
	map->parts[map->nparts].len = len;
	map->nparts++;
	map->bounce_used = off + len;
	*pa = map->bounce_pa + off;
	return 0;
}

static int
fbsdkpi_load_buffer(bus_dma_tag_t dmat, bus_dmamap_t map, void *buf,
    bus_size_t buflen, struct pmap *pmap, int flags, bus_dma_segment_t *segs,
    int *segp)
{
	char *va = buf;
	unsigned long long p;
	bus_addr_t pa;
	bus_size_t n;
	int error;

	while (buflen > 0) {
		/* A part in one page. */
		n = MIN(buflen, PAGE_SIZE - ((uintptr_t)va & PAGE_MASK));
		if (map->mem_va != NULL && va >= map->mem_va &&
		    va < map->mem_va + map->mem_size)
			pa = map->mem_pa + (va - map->mem_va);
		else {
			if (fbsdkpi_host_vtophys(va, n, &p) != 0)
				return EFAULT;
			pa = p;
		}
		if (must_bounce(dmat, pa, n) &&
		    (error = add_bounce(dmat, map, va, n, &pa)) != 0)
			return error;
		if ((error = add_segment(dmat, map, pa, n, segs, segp)) != 0)
			return error;
		va += n;
		buflen -= n;
	}
	return 0;
}

static int
fbsdkpi_load_phys(bus_dma_tag_t dmat, bus_dmamap_t map, vm_paddr_t buf,
    bus_size_t buflen, int flags, bus_dma_segment_t *segs, int *segp)
{

	if (must_bounce(dmat, buf, buflen))
		return EFBIG;
	return add_segment(dmat, map, buf, buflen, segs, segp);
}

/* A load never waits, thus the map keeps no callback. */
static void
fbsdkpi_map_waitok(bus_dma_tag_t dmat, bus_dmamap_t map,
    struct memdesc *mem, bus_dmamap_callback_t *callback, void *callback_arg)
{
}

static bus_dma_segment_t *
fbsdkpi_map_complete(bus_dma_tag_t dmat, bus_dmamap_t map,
    bus_dma_segment_t *segs, int nsegs, int error)
{

	return segs != NULL ? segs : map->segs;
}

static void
fbsdkpi_map_unload(bus_dma_tag_t dmat, bus_dmamap_t map)
{

	map->nparts = 0;
	map->bounce_used = 0;
}

static void
fbsdkpi_map_sync(bus_dma_tag_t dmat, bus_dmamap_t map, bus_dmasync_op_t op)
{
	struct bounce_part *bp;
	int i;

	if (op & BUS_DMASYNC_PREWRITE)
		for (i = 0, bp = map->parts; i < map->nparts; i++, bp++)
			memcpy(bp->bounce, bp->buf, bp->len);
	/*
	 * The memory of x86 is coherent for DMA. The fence orders the
	 * accesses of the CPU before and after the transfer of the device.
	 */
	__asm volatile("mfence" ::: "memory");
	if (op & BUS_DMASYNC_POSTREAD)
		for (i = 0, bp = map->parts; i < map->nparts; i++, bp++)
			memcpy(bp->buf, bp->bounce, bp->len);
}

struct bus_dma_impl bus_dma_bounce_impl = {
	.tag_create = fbsdkpi_tag_create,
	.tag_destroy = fbsdkpi_tag_destroy,
	.tag_set_domain = fbsdkpi_tag_set_domain,
	.id_mapped = fbsdkpi_id_mapped,
	.map_create = fbsdkpi_map_create,
	.map_destroy = fbsdkpi_map_destroy,
	.mem_alloc = fbsdkpi_mem_alloc,
	.mem_free = fbsdkpi_mem_free,
	.load_ma = bus_dmamap_load_ma_triv,
	.load_phys = fbsdkpi_load_phys,
	.load_buffer = fbsdkpi_load_buffer,
	.map_waitok = fbsdkpi_map_waitok,
	.map_complete = fbsdkpi_map_complete,
	.map_unload = fbsdkpi_map_unload,
	.map_sync = fbsdkpi_map_sync,
};

/* There is one memory domain. */
int
vm_phys_domain_match(int prefer, vm_paddr_t low, vm_paddr_t high)
{

	return 0;
}

/*
 * The process has one address space: kernel_pmap (the pmap of
 * bus_dmamap_load) is not used.
 */
struct pmap kernel_pmap_store;

/* There are no block I/O requests (bio). */
struct memdesc
memdesc_bio(struct bio *bio)
{

	panic("memdesc_bio: bio is not available");
}

/* The physical address of a virtual address of the process, or 0. */
vm_paddr_t
pmap_extract(pmap_t pmap __unused, vm_offset_t va)
{

	return (pmap_kextract(va));
}

/* The physical address of a kernel virtual address, or 0. */
vm_paddr_t
pmap_kextract(vm_offset_t va)
{
	unsigned long long pa;

	if (fbsdkpi_host_vtophys((void *)va, 1, &pa) != 0)
		return (0);
	return (pa);
}
