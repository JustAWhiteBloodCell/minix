/*
 * DMA memory of the NetBSD kernel programming interface (bus_dma):
 * physically contiguous memory below 4 GB from alloc_contig(). Each
 * allocation has one segment. x86 keeps DMA coherent with the caches,
 * thus bus_dmamap_sync() only orders the memory accesses.
 */
#include <nbkpi.h>

#include <machine/vmparam.h>

/* The allocations, to find the physical address of a mapping. */
struct dma_alloc {
	void		*va;
	bus_addr_t	pa;
	bus_size_t	len;
	struct dma_alloc *next;
};
static struct dma_alloc *dma_allocs;

int
bus_dmamem_alloc(bus_dma_tag_t tag, bus_size_t size, bus_size_t align,
    bus_size_t boundary, bus_dma_segment_t *segs, int nsegs, int *rsegs,
    int flags)
{
	struct dma_alloc *a;
	phys_bytes pa;
	void *va;
	int acflags = AC_ALIGN4K;

	(void)tag; (void)flags;
	if (nsegs < 1)
		return EINVAL;
	if (align > 65536 || (boundary != 0 && boundary < size))
		return EINVAL;
	if (align > 4096 || boundary != 0)
		acflags |= AC_ALIGN64K;
	size = roundup(size, PAGE_SIZE);
	if ((va = alloc_contig(size, acflags, &pa)) == NULL)
		return ENOMEM;
	/* A 64 KB aligned allocation crosses no boundary of 64 KB or more. */
	if (boundary != 0 && (pa & ~(boundary - 1)) !=
	    ((pa + size - 1) & ~(boundary - 1))) {
		free_contig(va, size);
		return EINVAL;
	}
	a = kmem_alloc(sizeof(*a), KM_SLEEP);
	a->va = va;
	a->pa = pa;
	a->len = size;
	a->next = dma_allocs;
	dma_allocs = a;

	segs[0].ds_addr = pa;
	segs[0].ds_len = size;
	segs[0]._ds_vaddr = va;
	*rsegs = 1;
	return 0;
}

void
bus_dmamem_free(bus_dma_tag_t tag, bus_dma_segment_t *segs, int nsegs)
{
	struct dma_alloc **ap, *a;

	(void)tag; (void)nsegs;
	for (ap = &dma_allocs; (a = *ap) != NULL; ap = &a->next) {
		if (a->va == segs[0]._ds_vaddr) {
			*ap = a->next;
			free_contig(a->va, a->len);
			kmem_free(a, sizeof(*a));
			return;
		}
	}
	panic("bus_dmamem_free: unknown segment %p", segs[0]._ds_vaddr);
}

int
bus_dmamem_map(bus_dma_tag_t tag, bus_dma_segment_t *segs, int nsegs,
    size_t size, void **kvap, int flags)
{
	(void)tag; (void)nsegs; (void)size; (void)flags;
	*kvap = segs[0]._ds_vaddr;
	return 0;
}

void
bus_dmamem_unmap(bus_dma_tag_t tag, void *kva, size_t size)
{
	/* The mapping stays until bus_dmamem_free(). */
	(void)tag; (void)kva; (void)size;
}

int
bus_dmamap_create(bus_dma_tag_t tag, bus_size_t size, int nsegs,
    bus_size_t maxsegsz, bus_size_t boundary, int flags, bus_dmamap_t *mapp)
{
	bus_dmamap_t map;

	(void)tag; (void)size; (void)boundary; (void)flags;
	if (nsegs < 1)
		return EINVAL;
	map = kmem_zalloc(sizeof(*map), KM_SLEEP);
	map->dm_maxsegsz = maxsegsz;
	*mapp = map;
	return 0;
}

void
bus_dmamap_destroy(bus_dma_tag_t tag, bus_dmamap_t map)
{
	(void)tag;
	kmem_free(map, sizeof(*map));
}

/* Load a map with memory of bus_dmamem_alloc(): one segment. */
int
bus_dmamap_load(bus_dma_tag_t tag, bus_dmamap_t map, void *buf,
    bus_size_t size, struct proc *p, int flags)
{
	struct dma_alloc *a;
	uintptr_t va = (uintptr_t)buf;

	(void)tag; (void)p; (void)flags;
	for (a = dma_allocs; a != NULL; a = a->next) {
		if (va >= (uintptr_t)a->va &&
		    va + size <= (uintptr_t)a->va + a->len) {
			map->dm_segs[0].ds_addr = a->pa + (va - (uintptr_t)a->va);
			map->dm_segs[0].ds_len = size;
			map->dm_segs[0]._ds_vaddr = buf;
			map->dm_nsegs = 1;
			map->dm_mapsize = size;
			return 0;
		}
	}
	return EINVAL;
}

void
bus_dmamap_unload(bus_dma_tag_t tag, bus_dmamap_t map)
{
	(void)tag;
	map->dm_nsegs = 0;
	map->dm_mapsize = 0;
}

void
bus_dmamap_sync(bus_dma_tag_t tag, bus_dmamap_t map, bus_addr_t off,
    bus_size_t len, int ops)
{
	(void)tag; (void)map; (void)off; (void)len; (void)ops;
	__asm volatile("mfence" ::: "memory");
}
