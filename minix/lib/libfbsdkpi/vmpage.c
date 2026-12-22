/*
 * Pages (vm_page), VM objects (vm_object), the device pager and mmap(2) of
 * a device.
 *
 * The pages of the shim are in chunks (fbsdkpi_host.h). Each chunk has an
 * array of struct vm_page, one for each page. The direct map of FreeBSD
 * (PHYS_TO_DMAP(), DMAP_TO_PHYS(), machine/vmparam.h of the shim) gives
 * the address of a page in its chunk: a table finds the page of a physical
 * address. Free pages are on a free list. Contiguous pages (more than one
 * page) get a chunk of their own.
 *
 * A VM object has its pages in a radix tree, as in FreeBSD. For mmap(2) of
 * a device (vm_mmap_object()), the shim gets each page of the range from
 * the object, or from the pager of the object, and gives it to a memory
 * object of VM for the object (fbsdkpi_page_host): a page of a chunk goes
 * as a link, and a fictitious page (device memory) goes as its physical
 * address. A driver can register a range of device memory
 * (vm_phys_fictitious_reg_range()): then PHYS_TO_VM_PAGE() gives a
 * fictitious page for each page of the range, as LinuxKPI needs for
 * vmf_insert_pfn() of a BAR. The scatter/gather pager (OBJT_SG) gives
 * fictitious pages at the addresses of its list. The process that maps the device then has the pages. When the
 * driver frees a page that went to a memory object, the chunk gets a new
 * page at its place: the processes that map the old page keep it.
 *
 * The limits: the pages of a mapping are set when the process maps it,
 * not at a page fault; the memory attribute of a page (for example
 * write-combining) does not go to the mapping; chunks do not go back to
 * VM.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/conf.h>
#include <sys/kernel.h>
#include <sys/lock.h>
#include <sys/malloc.h>
#include <sys/mman.h>
#include <sys/mutex.h>
#include <sys/pctrie.h>
#include <sys/proc.h>
#include <sys/rwlock.h>
#include <sys/sglist.h>
#include <sys/sx.h>
#include <sys/vmmeter.h>

#include <vm/vm.h>
#include <vm/vm_param.h>
#include <vm/vm_extern.h>
#include <vm/vm_object.h>
#include <vm/vm_page.h>
#include <vm/vm_pageout.h>
#include <vm/vm_pager.h>
#include <vm/vm_phys.h>
#include <vm/vm_radix.h>
#include <vm/swap_pager.h>
#include <vm/pmap.h>
#include <vm/vm_map.h>

#include "fbsdkpi_host.h"
#include "shim.h"

static MALLOC_DEFINE(M_VMPAGE, "vmpage", "pages and VM objects");

#define	CHUNK_PAGES	1024		/* the pages of a chunk of one-page
					 * allocations */
#define	NHASH		4096

struct chunk {
	char		*va;
	u_long		 npages;
	int		 obj;		/* memory object, or -1 */
	struct vm_page	*pages;
	struct vm_page	**hnext;	/* the next page in the hash chain */
	uint8_t		*exported;	/* the page went to a memory object */
};

static const struct fbsdkpi_page_host *page_host;
static struct mtx page_mtx;
MTX_SYSINIT(page_mtx, &page_mtx, "vmpage", MTX_DEF);
static struct chunk *chunks;
static int nchunks, maxchunks;
static struct vm_page *phash[NHASH];
static TAILQ_HEAD(, vm_page) page_free = TAILQ_HEAD_INITIALIZER(page_free);

void
fbsdkpi_page_init(const struct fbsdkpi_page_host *host)
{

	page_host = host;
}

static u_int
phash_index(vm_paddr_t pa)
{

	return ((pa >> PAGE_SHIFT) % NHASH);
}

/* The chunk and the index of a page of a chunk. Call with page_mtx. */
static struct chunk *
page_chunk(vm_page_t m, u_long *index)
{
	int i;

	for (i = 0; i < nchunks; i++)
		if (m >= chunks[i].pages &&
		    m < chunks[i].pages + chunks[i].npages) {
			*index = m - chunks[i].pages;
			return (&chunks[i]);
		}
	return (NULL);
}

static void
phash_add(struct chunk *c, u_long i)
{
	u_int h = phash_index(c->pages[i].phys_addr);

	c->hnext[i] = phash[h];
	phash[h] = &c->pages[i];
}

static void
phash_remove(struct chunk *c, u_long i)
{
	struct vm_page **pp;
	struct chunk *pc;
	u_long pi;

	for (pp = &phash[phash_index(c->pages[i].phys_addr)]; *pp != NULL;) {
		if (*pp == &c->pages[i]) {
			*pp = c->hnext[i];
			return;
		}
		pc = page_chunk(*pp, &pi);
		pp = &pc->hnext[pi];
	}
}

/* The page of a chunk at physical address 'pa'. Call with page_mtx. */
static vm_page_t
phash_find(vm_paddr_t pa, struct chunk **cp, u_long *ip)
{
	struct chunk *c;
	vm_page_t m;
	u_long i;

	pa &= ~(vm_paddr_t)PAGE_MASK;
	for (m = phash[phash_index(pa)]; m != NULL; m = c->hnext[i]) {
		c = page_chunk(m, &i);
		if (m->phys_addr == pa) {
			if (cp != NULL)
				*cp = c;
			if (ip != NULL)
				*ip = i;
			return (m);
		}
	}
	return (NULL);
}

static void
page_init(vm_page_t m, vm_paddr_t pa)
{

	memset(m, 0, sizeof(*m));
	m->phys_addr = pa;
	m->a.queue = PQ_NONE;
	m->oflags = VPO_UNMANAGED;
	m->busy_lock = VPB_FREED;
	m->md.pat_mode = VM_MEMATTR_DEFAULT;
}

/*
 * Make a chunk of 'npages' pages. With 'tofree', its pages go on the free
 * list. Give the index of the chunk, or -1. The table of chunks can move:
 * use a chunk only with page_mtx.
 */
static int
chunk_new(u_long npages, int flags, bool tofree)
{
	unsigned long long *pa;
	struct chunk *c, *nc;
	void *va;
	u_long i;
	int obj = -1, n;

	pa = malloc(npages * sizeof(*pa), M_VMPAGE, M_WAITOK);
	if (page_host != NULL) {
		if (page_host->chunk_alloc(npages, flags, &obj, &va, pa) != 0) {
			free(pa, M_VMPAGE);
			return (-1);
		}
	} else {
		/* Not a system service: the address is the key of a page. */
		if ((va = fbsdkpi_host_anon_chunk(npages, flags)) == NULL) {
			free(pa, M_VMPAGE);
			return (-1);
		}
		for (i = 0; i < npages; i++)
			pa[i] = (uintptr_t)va + i * PAGE_SIZE;
	}

	mtx_lock(&page_mtx);
	if (nchunks == maxchunks) {
		n = maxchunks == 0 ? 16 : maxchunks * 2;
		mtx_unlock(&page_mtx);
		nc = malloc(n * sizeof(*nc), M_VMPAGE, M_WAITOK | M_ZERO);
		mtx_lock(&page_mtx);
		if (nchunks == maxchunks) {
			if (chunks != NULL)
				memcpy(nc, chunks, nchunks * sizeof(*nc));
			free(chunks, M_VMPAGE);
			chunks = nc;
			maxchunks = n;
		} else
			free(nc, M_VMPAGE);
	}
	n = nchunks;
	c = &chunks[n];
	c->va = va;
	c->npages = npages;
	c->obj = obj;
	c->pages = malloc(npages * sizeof(*c->pages), M_VMPAGE, M_NOWAIT);
	c->hnext = malloc(npages * sizeof(*c->hnext), M_VMPAGE, M_NOWAIT);
	c->exported = malloc(npages, M_VMPAGE, M_NOWAIT | M_ZERO);
	if (c->pages == NULL || c->hnext == NULL || c->exported == NULL)
		panic("vmpage: no memory for a chunk");
	for (i = 0; i < npages; i++) {
		page_init(&c->pages[i], pa[i]);
		phash_add(c, i);
		if (tofree)
			TAILQ_INSERT_TAIL(&page_free, &c->pages[i], plinks.q);
	}
	nchunks++;
	mtx_unlock(&page_mtx);
	free(pa, M_VMPAGE);
	return (n);
}

/* Prepare a page that the caller allocated (vm_page_alloc_noobj(9)). */
static void
page_alloced(vm_page_t m, int req)
{

	m->object = NULL;
	m->pindex = 0;
	m->ref_count = (req & VM_ALLOC_WIRED) != 0 ? 1 : 0;
	m->busy_lock = VPB_UNBUSIED;
	m->flags = 0;
	m->oflags = VPO_UNMANAGED;
	m->valid = 0;
	m->dirty = 0;
	if ((req & VM_ALLOC_ZERO) != 0) {
		pmap_zero_page(m);
		m->flags |= PG_ZERO;
	}
}

vm_page_t
vm_page_alloc_noobj(int req)
{
	vm_page_t m;

	mtx_lock(&page_mtx);
	while ((m = TAILQ_FIRST(&page_free)) == NULL) {
		mtx_unlock(&page_mtx);
		if (chunk_new(CHUNK_PAGES, 0, true) < 0)
			return (NULL);
		mtx_lock(&page_mtx);
	}
	TAILQ_REMOVE(&page_free, m, plinks.q);
	mtx_unlock(&page_mtx);
	page_alloced(m, req);
	return (m);
}

vm_page_t
vm_page_alloc_noobj_domain(int domain __unused, int req)
{

	return (vm_page_alloc_noobj(req));
}

vm_page_t
vm_page_alloc_noobj_contig(int req, u_long npages, vm_paddr_t low,
    vm_paddr_t high, u_long alignment, vm_paddr_t boundary,
    vm_memattr_t memattr)
{
	struct vm_page *pages;
	vm_paddr_t pa;
	u_long i, extra, first;
	int flags = FBSDKPI_PAGE_CONTIG, n;

	if (npages == 0)
		return (NULL);
	if (high < 0xffffffffULL)
		return (NULL);
	if (high < ~(vm_paddr_t)0 && high < (1ULL << 52))
		flags |= FBSDKPI_PAGE_LOWER4G;
	if (alignment < PAGE_SIZE)
		alignment = PAGE_SIZE;
	extra = page_host != NULL ? alignment / PAGE_SIZE - 1 : 0;
	if ((n = chunk_new(npages + extra, flags, false)) < 0)
		return (NULL);

	mtx_lock(&page_mtx);
	pages = chunks[n].pages;
	for (first = 0; first <= extra; first++)
		if ((pages[first].phys_addr & (alignment - 1)) == 0)
			break;
	if (page_host == NULL)
		first = 0;
	pa = first <= extra ? pages[first].phys_addr : 0;
	/* The pages that the caller does not get go on the free list. */
	for (i = 0; i < npages + extra; i++)
		if (i < first || i >= first + npages || first > extra)
			TAILQ_INSERT_TAIL(&page_free, &pages[i], plinks.q);
	mtx_unlock(&page_mtx);
	if (first > extra || pa < low || (page_host != NULL && boundary != 0 &&
	    (pa & ~(boundary - 1)) !=
	    ((pa + npages * PAGE_SIZE - 1) & ~(boundary - 1)))) {
		if (first <= extra) {
			mtx_lock(&page_mtx);
			for (i = 0; i < npages; i++)
				TAILQ_INSERT_TAIL(&page_free,
				    &pages[first + i], plinks.q);
			mtx_unlock(&page_mtx);
		}
		return (NULL);
	}
	for (i = 0; i < npages; i++) {
		page_alloced(&pages[first + i], req);
		pages[first + i].md.pat_mode = memattr;
	}
	return (&pages[first]);
}

vm_page_t
vm_page_alloc_noobj_contig_domain(int domain __unused, int req,
    u_long npages, vm_paddr_t low, vm_paddr_t high, u_long alignment,
    vm_paddr_t boundary, vm_memattr_t memattr)
{

	return (vm_page_alloc_noobj_contig(req, npages, low, high, alignment,
	    boundary, memattr));
}

int
vm_page_reclaim_contig(int req __unused, u_long npages __unused,
    vm_paddr_t low __unused, vm_paddr_t high __unused,
    u_long alignment __unused, vm_paddr_t boundary __unused)
{

	/* The shim has no pages to reclaim. */
	return (ENOMEM);
}

void
vm_wait(vm_object_t obj __unused)
{

	/* Memory can come free in VM: wait a little before a new try. */
	pause("vmwait", hz / 100 + 1);
}

/* Free a page of a chunk. */
static void
page_free_chunk(vm_page_t m)
{
	unsigned long long pa;
	struct chunk *c;
	char *va;
	u_long i;
	int obj;

	mtx_lock(&page_mtx);
	if ((c = page_chunk(m, &i)) == NULL)
		panic("vm_page_free: page %p is not a page of the shim", m);
	if (c->exported[i]) {
		/* Processes can map the page: the chunk gets a new page. */
		obj = c->obj;
		va = c->va;
		mtx_unlock(&page_mtx);
		if (page_host->chunk_renew(obj, va, i, &pa) != 0)
			panic("vm_page_free: cannot renew a page");
		mtx_lock(&page_mtx);
		c = page_chunk(m, &i);
		phash_remove(c, i);
		m->phys_addr = pa;
		phash_add(c, i);
		c->exported[i] = 0;
	}
	m->busy_lock = VPB_FREED;
	m->ref_count = 0;
	m->object = NULL;
	TAILQ_INSERT_TAIL(&page_free, m, plinks.q);
	mtx_unlock(&page_mtx);
}

void
vm_page_free(vm_page_t m)
{

	if (m->object != NULL) {
		VM_OBJECT_ASSERT_WLOCKED(m->object);
		(void)vm_page_remove(m);
	}
	if ((m->flags & PG_FICTITIOUS) != 0) {
		vm_page_putfake(m);
		return;
	}
	page_free_chunk(m);
}

/*
 * kmem_alloc_contig(9): wired pages of the direct map, which are zero. In
 * FreeBSD the memory is in the kernel map. A process of MINIX has no
 * kernel map: LinuxKPI frees memory outside the kernel map as pages of the
 * direct map (linux_free_kmem() for free_pages()), and virt_to_page() finds
 * the page of an address of the direct map. One page comes from the free
 * list; more pages, or pages below a limit, are contiguous pages of a chunk
 * of their own. Memory below a limit under 4 GB comes from the host, as
 * contigmalloc(9) gives it: kmem_free() frees it, free_pages() cannot.
 */
void *
kmem_alloc_contig(vm_size_t size, int flags, vm_paddr_t low, vm_paddr_t high,
    u_long alignment, vm_paddr_t boundary, vm_memattr_t memattr)
{
	u_long i, npages = atop(round_page(size));
	int req = VM_ALLOC_WIRED | VM_ALLOC_ZERO;
	vm_page_t m;

	if (npages == 1 && low == 0 && high == ~(vm_paddr_t)0 &&
	    alignment <= PAGE_SIZE) {
		if ((m = vm_page_alloc_noobj(req)) != NULL)
			m->md.pat_mode = memattr;
	} else
		m = vm_page_alloc_noobj_contig(req, npages, low, high,
		    alignment, boundary, memattr);
	if (m == NULL)
		return (contigmalloc(size, M_DEVBUF, flags, low, high,
		    alignment, boundary));
	for (i = 0; i < npages; i++)
		m[i].flags &= ~PG_ZERO;
	return ((void *)PHYS_TO_DMAP(VM_PAGE_TO_PHYS(m)));
}

/* kmem_free(9): the pages of the direct map, or memory of the host. */
void
kmem_free(void *addr, vm_size_t size)
{
	vm_offset_t va = (vm_offset_t)addr;
	vm_page_t m;
	u_long i;

	if (!VIRT_IN_DMAP(va)) {
		fbsdkpi_host_free(addr);
		return;
	}
	for (i = 0; i < atop(round_page(size)); i++) {
		m = PHYS_TO_VM_PAGE(DMAP_TO_PHYS(va + ptoa(i)));
		if (vm_page_unwire_noq(m))
			vm_page_free(m);
	}
}

void	(*fbsdkpi_sg_pager_dealloc)(vm_object_t);

/*
 * The ranges of fictitious pages (vm_phys_fictitious_reg_range()), in the
 * sequence of registration.
 *
 * A range can contain a different range: for example, i915 registers the
 * GTT aperture, and the fbdev emulation of i915 registers its frame buffer,
 * which is in the aperture. Each range has its own pages, but an address
 * must have one fictitious page: PHYS_TO_VM_PAGE() gives the page of the
 * first registered range that contains the address. Ranges that overlap
 * but do not contain each other are an error (EBUSY).
 */
struct fict_range {
	TAILQ_ENTRY(fict_range) link;
	vm_paddr_t	 start;
	vm_paddr_t	 end;
	vm_page_t	 pages;
};
static TAILQ_HEAD(, fict_range) fict_ranges =
    TAILQ_HEAD_INITIALIZER(fict_ranges);

int
vm_phys_fictitious_reg_range(vm_paddr_t start, vm_paddr_t end,
    vm_memattr_t memattr)
{
	struct fict_range *fr, *o;
	long i, n;

	if ((start & PAGE_MASK) != 0 || (end & PAGE_MASK) != 0 || end <= start)
		return (EINVAL);
	n = (end - start) / PAGE_SIZE;
	fr = malloc(sizeof(*fr), M_VMPAGE, M_WAITOK);
	fr->pages = malloc(n * sizeof(*fr->pages), M_VMPAGE, M_WAITOK);
	fr->start = start;
	fr->end = end;
	for (i = 0; i < n; i++) {
		vm_page_initfake(&fr->pages[i], start + i * PAGE_SIZE, memattr);
		/* The pages stay: an object does not free them. */
		fr->pages[i].oflags &= ~VPO_UNMANAGED;
		fr->pages[i].busy_lock = VPB_UNBUSIED;
	}
	mtx_lock(&page_mtx);
	TAILQ_FOREACH(o, &fict_ranges, link) {
		if (end <= o->start || o->end <= start)
			continue;	/* no overlap */
		if ((o->start <= start && end <= o->end) ||
		    (start <= o->start && o->end <= end))
			continue;	/* one range contains the other */
		break;
	}
	if (o == NULL)
		TAILQ_INSERT_TAIL(&fict_ranges, fr, link);
	mtx_unlock(&page_mtx);
	if (o != NULL) {
		free(fr->pages, M_VMPAGE);
		free(fr, M_VMPAGE);
		return (EBUSY);
	}
	return (0);
}

void
vm_phys_fictitious_unreg_range(vm_paddr_t start, vm_paddr_t end)
{
	struct fict_range *fr;

	mtx_lock(&page_mtx);
	TAILQ_FOREACH(fr, &fict_ranges, link)
		if (fr->start == start && fr->end == end)
			break;
	if (fr != NULL)
		TAILQ_REMOVE(&fict_ranges, fr, link);
	mtx_unlock(&page_mtx);
	if (fr == NULL)
		panic("vm_phys_fictitious_unreg_range: %#jx-%#jx is not a "
		    "range", (uintmax_t)start, (uintmax_t)end);
	free(fr->pages, M_VMPAGE);
	free(fr, M_VMPAGE);
}

/* The fictitious page of 'pa'. Call with page_mtx. */
static vm_page_t
fict_find(vm_paddr_t pa)
{
	struct fict_range *fr;

	TAILQ_FOREACH(fr, &fict_ranges, link)
		if (pa >= fr->start && pa < fr->end)
			return (&fr->pages[(pa - fr->start) / PAGE_SIZE]);
	return (NULL);
}

vm_page_t
vm_phys_fictitious_to_vm_page(vm_paddr_t pa)
{
	vm_page_t m;

	mtx_lock(&page_mtx);
	m = fict_find(pa);
	mtx_unlock(&page_mtx);
	return (m);
}

vm_page_t
PHYS_TO_VM_PAGE(vm_paddr_t pa)
{
	vm_page_t m;

	mtx_lock(&page_mtx);
	if ((m = phash_find(pa, NULL, NULL)) == NULL)
		m = fict_find(pa);
	mtx_unlock(&page_mtx);
	return (m);
}

/* The direct map (machine/vmparam.h): the pages of the chunks. */
int
fbsdkpi_phys_in_dmap(vm_paddr_t pa)
{
	vm_page_t m;

	mtx_lock(&page_mtx);
	m = phash_find(pa, NULL, NULL);
	mtx_unlock(&page_mtx);
	return (m != NULL);
}

vm_offset_t
fbsdkpi_phys_to_dmap(vm_paddr_t pa)
{
	struct chunk *c;
	vm_offset_t va;
	u_long i;

	mtx_lock(&page_mtx);
	if (phash_find(pa, &c, &i) == NULL)
		panic("PHYS_TO_DMAP: %#jx is not a page of the shim",
		    (uintmax_t)pa);
	va = (vm_offset_t)c->va + i * PAGE_SIZE + (pa & PAGE_MASK);
	mtx_unlock(&page_mtx);
	return (va);
}

static struct chunk *
dmap_chunk(vm_offset_t va)
{
	int i;

	for (i = 0; i < nchunks; i++)
		if (va >= (vm_offset_t)chunks[i].va &&
		    va < (vm_offset_t)chunks[i].va + chunks[i].npages *
		    PAGE_SIZE)
			return (&chunks[i]);
	return (NULL);
}

int
fbsdkpi_virt_in_dmap(vm_offset_t va)
{
	int r;

	mtx_lock(&page_mtx);
	r = dmap_chunk(va) != NULL;
	mtx_unlock(&page_mtx);
	return (r);
}

vm_paddr_t
fbsdkpi_dmap_to_phys(vm_offset_t va)
{
	struct chunk *c;
	vm_paddr_t pa;
	u_long i;

	mtx_lock(&page_mtx);
	if ((c = dmap_chunk(va)) == NULL)
		panic("DMAP_TO_PHYS: %#jx is not a page of the shim",
		    (uintmax_t)va);
	i = (va - (vm_offset_t)c->va) / PAGE_SIZE;
	pa = c->pages[i].phys_addr + (va & PAGE_MASK);
	mtx_unlock(&page_mtx);
	return (pa);
}

void
pmap_zero_page(vm_page_t m)
{

	memset((void *)PHYS_TO_DMAP(VM_PAGE_TO_PHYS(m)), 0, PAGE_SIZE);
}

void
pmap_copy_page(vm_page_t src, vm_page_t dst)
{

	memcpy((void *)PHYS_TO_DMAP(VM_PAGE_TO_PHYS(dst)),
	    (void *)PHYS_TO_DMAP(VM_PAGE_TO_PHYS(src)), PAGE_SIZE);
}

/* The shim has no page daemon: a reference to a page has no effect. */
void
vm_page_reference(vm_page_t m __unused)
{
}

/* The shim has no swap space. */
void
swap_pager_status(int *total, int *used)
{

	*total = 0;
	*used = 0;
}

/*
 * The page faults of the shim (copyin(9), the direct map) do not sleep in
 * the pager, thus there is nothing to disable.
 */
int
vm_fault_disable_pagefaults(void)
{

	return (0);
}

void
vm_fault_enable_pagefaults(int save __unused)
{
}

/* The error of a mapping function as an errno (vm_mmap.c of FreeBSD). */
int
vm_mmap_to_errno(int rv)
{

	switch (rv) {
	case KERN_SUCCESS:
		return (0);
	case KERN_INVALID_ADDRESS:
	case KERN_NO_SPACE:
		return (ENOMEM);
	case KERN_PROTECTION_FAILURE:
		return (EACCES);
	default:
		return (EINVAL);
	}
}

/*
 * A page that went to a memory object can be in the mappings of processes.
 * Device memory can always be.
 */
bool
pmap_page_is_mapped(vm_page_t m)
{
	struct chunk *c;
	u_long i;
	bool r;

	if ((m->flags & PG_FICTITIOUS) != 0)
		return (true);
	mtx_lock(&page_mtx);
	r = (c = page_chunk(m, &i)) != NULL && c->exported[i];
	mtx_unlock(&page_mtx);
	return (r);
}

void
pmap_page_set_memattr(vm_page_t m, vm_memattr_t ma)
{

	m->md.pat_mode = ma;
}

/*
 * Wirings, busy and valid state.
 */
void
vm_page_wire(vm_page_t m)
{

	atomic_add_int(&m->ref_count, 1);
}

bool
vm_page_unwire_noq(vm_page_t m)
{
	u_int old;

	old = atomic_fetchadd_int(&m->ref_count, -1);
	KASSERT(VPRC_WIRE_COUNT(old) != 0,
	    ("vm_page_unwire_noq: counter underflow for page %p", m));
	return (VPRC_WIRE_COUNT(old) == 1);
}

void
vm_page_unwire(vm_page_t m, uint8_t queue __unused)
{
	u_int old;

	old = atomic_fetchadd_int(&m->ref_count, -1);
	KASSERT(VPRC_WIRE_COUNT(old) != 0,
	    ("vm_page_unwire: counter underflow for page %p", m));
	/* The last reference: the page is in no object, free it. */
	if (old == 1)
		vm_page_free(m);
}

bool
vm_page_busy_acquire(vm_page_t m, int allocflags)
{

	if ((allocflags & VM_ALLOC_SBUSY) != 0)
		m->busy_lock = VPB_SHARERS_WORD(1);
	else
		m->busy_lock = VPB_CURTHREAD_EXCLUSIVE;
	return (true);
}

void
vm_page_xunbusy_hard(vm_page_t m)
{

	m->busy_lock = VPB_UNBUSIED;
}

void
vm_page_xunbusy_hard_unchecked(vm_page_t m)
{

	m->busy_lock = VPB_UNBUSIED;
}

void
vm_page_valid(vm_page_t m)
{

	m->valid = VM_PAGE_BITS_ALL;
}

void
vm_page_dirty_KBI(vm_page_t m)
{

	m->dirty = VM_PAGE_BITS_ALL;
}

/*
 * Fictitious pages: device memory.
 */
void
vm_page_initfake(vm_page_t m, vm_paddr_t paddr, vm_memattr_t memattr)
{

	memset(m, 0, sizeof(*m));
	m->phys_addr = paddr;
	m->a.queue = PQ_NONE;
	m->flags = PG_FICTITIOUS;
	m->oflags = VPO_UNMANAGED;
	m->busy_lock = VPB_CURTHREAD_EXCLUSIVE;
	m->ref_count = 1;
	m->valid = VM_PAGE_BITS_ALL;
	m->md.pat_mode = memattr;
}

vm_page_t
vm_page_getfake(vm_paddr_t paddr, vm_memattr_t memattr)
{
	vm_page_t m;

	m = malloc(sizeof(*m), M_VMPAGE, M_WAITOK);
	vm_page_initfake(m, paddr, memattr);
	return (m);
}

void
vm_page_updatefake(vm_page_t m, vm_paddr_t paddr, vm_memattr_t memattr)
{

	m->phys_addr = paddr;
	m->md.pat_mode = memattr;
}

void
vm_page_putfake(vm_page_t m)
{

	KASSERT((m->flags & PG_FICTITIOUS) != 0,
	    ("vm_page_putfake: page %p is not fictitious", m));
	free(m, M_VMPAGE);
}

/*
 * The pages of VM objects.
 */
int
vm_page_insert(vm_page_t m, vm_object_t object, vm_pindex_t pindex)
{

	VM_OBJECT_ASSERT_WLOCKED(object);
	m->object = object;
	m->pindex = pindex;
	if (vm_radix_insert(&object->rtree, m) != 0) {
		m->object = NULL;
		return (ENOMEM);
	}
	m->ref_count |= VPRC_OBJREF;
	object->resident_page_count++;
	return (0);
}

int
vm_page_iter_insert(vm_page_t m, vm_object_t object, vm_pindex_t pindex,
    struct pctrie_iter *pages)
{

	VM_OBJECT_ASSERT_WLOCKED(object);
	m->object = object;
	m->pindex = pindex;
	if (vm_radix_iter_insert(pages, m) != 0) {
		m->object = NULL;
		return (ENOMEM);
	}
	m->ref_count |= VPRC_OBJREF;
	object->resident_page_count++;
	return (0);
}

/* Remove a page from its object. Give true if no wiring keeps the page. */
bool
vm_page_remove(vm_page_t m)
{
	vm_object_t object = m->object;

	VM_OBJECT_ASSERT_WLOCKED(object);
	(void)vm_radix_remove(&object->rtree, m->pindex);
	object->resident_page_count--;
	m->object = NULL;
	m->ref_count &= ~VPRC_OBJREF;
	return (VPRC_WIRE_COUNT(m->ref_count) == 0);
}

void
vm_page_replace(vm_page_t mnew, vm_object_t object, vm_pindex_t pindex,
    vm_page_t mold)
{

	VM_OBJECT_ASSERT_WLOCKED(object);
	KASSERT(mold->object == object && mold->pindex == pindex,
	    ("vm_page_replace: page %p is not at %ju", mold,
	    (uintmax_t)pindex));
	if (vm_page_remove(mold))
		vm_page_free(mold);
	if (vm_page_insert(mnew, object, pindex) != 0)
		panic("vm_page_replace: no memory");
}

vm_page_t
vm_page_lookup(vm_object_t object, vm_pindex_t pindex)
{

	VM_OBJECT_ASSERT_LOCKED(object);
	return (vm_radix_lookup(&object->rtree, pindex));
}

void
vm_page_iter_init(struct pctrie_iter *pages, vm_object_t object)
{

	vm_radix_iter_init(pages, &object->rtree);
}

void
vm_page_iter_limit_init(struct pctrie_iter *pages, vm_object_t object,
    vm_pindex_t limit)
{

	vm_radix_iter_limit_init(pages, &object->rtree, limit);
}

vm_page_t
vm_page_alloc(vm_object_t object, vm_pindex_t pindex, int req)
{
	vm_page_t m;

	if ((m = vm_page_alloc_noobj(req & ~VM_ALLOC_NOBUSY)) == NULL)
		return (NULL);
	if (object->type != OBJT_DEVICE)
		m->oflags = 0;
	if (vm_page_insert(m, object, pindex) != 0) {
		vm_page_free(m);
		return (NULL);
	}
	if ((req & VM_ALLOC_NOBUSY) == 0)
		(void)vm_page_busy_acquire(m, req);
	return (m);
}

vm_page_t
vm_page_grab(vm_object_t object, vm_pindex_t pindex, int allocflags)
{
	vm_page_t m;

	VM_OBJECT_ASSERT_WLOCKED(object);
	if ((m = vm_page_lookup(object, pindex)) != NULL) {
		if ((allocflags & VM_ALLOC_WIRED) != 0)
			vm_page_wire(m);
		if ((allocflags & VM_ALLOC_NOBUSY) == 0)
			(void)vm_page_busy_acquire(m, allocflags);
		return (m);
	}
	if ((allocflags & VM_ALLOC_NOCREAT) != 0)
		return (NULL);
	m = vm_page_alloc(object, pindex, allocflags &
	    (VM_ALLOC_WIRED | VM_ALLOC_ZERO | VM_ALLOC_NOBUSY |
	    VM_ALLOC_SBUSY));
	if (m != NULL)
		vm_page_valid(m);
	return (m);
}

vm_page_t
vm_page_grab_iter(vm_object_t object, vm_pindex_t pindex, int allocflags,
    struct pctrie_iter *pages __unused)
{

	return (vm_page_grab(object, pindex, allocflags));
}

/*
 * A page of the object with valid data. The objects of the shim have no
 * pager with a backing store (swap or a file): the data of a page is only
 * in the page, and a new page is zero.
 */
int
vm_page_grab_valid(vm_page_t *mp, vm_object_t object, vm_pindex_t pindex,
    int allocflags)
{
	vm_page_t m;
	bool new;

	VM_OBJECT_ASSERT_WLOCKED(object);
	new = vm_page_lookup(object, pindex) == NULL;
	if (new && (allocflags & VM_ALLOC_NOCREAT) != 0) {
		*mp = NULL;
		return (VM_PAGER_FAIL);
	}
	if ((m = vm_page_grab(object, pindex, allocflags)) == NULL) {
		*mp = NULL;
		return (VM_PAGER_FAIL);
	}
	if (new)
		pmap_zero_page(m);
	*mp = m;
	return (VM_PAGER_OK);
}

/*
 * Remove the pages from 'start' to 'end' (0: to the end of the object).
 * A wired page stays for its wirings and is freed with the last one.
 * OBJPR_CLEANONLY removes only the pages that a pager can read again: the
 * objects of the shim have no pager, thus no page is removed.
 */
void
vm_object_page_remove(vm_object_t object, vm_pindex_t start, vm_pindex_t end,
    int options)
{
	vm_page_t m;

	VM_OBJECT_ASSERT_WLOCKED(object);
	if ((options & OBJPR_CLEANONLY) != 0)
		return;
	while ((m = vm_radix_lookup_ge(&object->rtree, start)) != NULL &&
	    (end == 0 || m->pindex < end)) {
		start = m->pindex + 1;
		if (vm_page_remove(m))
			vm_page_free(m);
	}
}

/*
 * The nodes of the radix trees of the objects. An empty child of a node is
 * PCTRIE_NULL, not NULL: pctrie_zone_init() makes a new node empty, as the
 * UMA zone of the nodes does in FreeBSD.
 */
smr_t vm_radix_smr;

void *
vm_radix_node_alloc(struct pctrie *ptree __unused)
{
	void *node;

	node = malloc(pctrie_node_size(), M_VMPAGE, M_NOWAIT);
	if (node != NULL)
		(void)pctrie_zone_init(node, 0, 0);
	return (node);
}

void
vm_radix_node_free(struct pctrie *ptree __unused, void *node)
{

	free(node, M_VMPAGE);
}

/*
 * VM objects. Each object that went to mmap(2) has a memory object of VM
 * (objmo), with the size of the largest range that went to it. The page
 * index in the memory object is the page index in the VM object.
 *
 * The shim is the pager of the memory object: a process that touches a
 * page that the memory object does not have (after a revoke) gets it from
 * the VM object (fbsdkpi_page_fault()). Thus the memory object keeps a
 * reference of the VM object while it has mappings ('held'), as the map
 * entries of FreeBSD do; VM tells when the last mapping goes
 * (fbsdkpi_page_unmapped()). pmap_remove_all() and
 * cdev_mgtdev_pager_free_pages() revoke the pages of the memory object.
 */
struct objmo {
	LIST_ENTRY(objmo) link;
	vm_object_t	 object;
	int		 mo;
	vm_pindex_t	 size;
	int		 held;	/* the memory object has a reference */
};
/* Orders the reference of a mapping and its drop. */
static struct sx objmo_sx;
SX_SYSINIT(objmo_sx, &objmo_sx, "objmo");
static LIST_HEAD(, objmo) objmos = LIST_HEAD_INITIALIZER(objmos);
/* The objects of the device pagers, by handle. */
static TAILQ_HEAD(, vm_object) dev_objects =
    TAILQ_HEAD_INITIALIZER(dev_objects);

vm_object_t
vm_object_allocate(objtype_t type, vm_pindex_t size)
{
	vm_object_t object;

	object = malloc(sizeof(*object), M_VMPAGE, M_WAITOK | M_ZERO);
	rw_init(&object->lock, "vmobject");
	vm_radix_init(&object->rtree);
	LIST_INIT(&object->shadow_head);
	object->type = type;
	object->size = size;
	object->ref_count = 1;
	object->memattr = VM_MEMATTR_DEFAULT;
	object->generation = 1;
	return (object);
}

void
vm_object_reference(vm_object_t object)
{

	if (object != NULL)
		atomic_add_int(&object->ref_count, 1);
}

int
vm_object_set_memattr(vm_object_t object, vm_memattr_t memattr)
{

	object->memattr = memattr;
	return (KERN_SUCCESS);
}

static int	object_page(vm_object_t object, vm_pindex_t pindex, int prot,
		    vm_page_t *mp);
static int	export_page(int mo, vm_pindex_t pindex, vm_page_t m);
static int	memattr_cache_mode(vm_memattr_t memattr);

/* Remove all pages from the object. */
static void
object_remove_pages(vm_object_t object)
{
	vm_page_t m;

	VM_OBJECT_ASSERT_WLOCKED(object);
	while ((m = vm_radix_lookup_ge(&object->rtree, 0)) != NULL) {
		if (vm_page_remove(m))
			vm_page_free(m);
		else if ((m->flags & PG_FICTITIOUS) != 0 &&
		    (m->oflags & VPO_UNMANAGED) != 0)
			/* A page of vm_page_getfake(), not of a range. */
			vm_page_putfake(m);
	}
}

/* The memory object of a VM object; -1 if it has none. */
static int
object_find_memobj(vm_object_t object, vm_pindex_t *size)
{
	struct objmo *om;
	int mo = -1;

	mtx_lock(&page_mtx);
	LIST_FOREACH(om, &objmos, link)
		if (om->object == object) {
			mo = om->mo;
			*size = om->size;
			break;
		}
	mtx_unlock(&page_mtx);
	return (mo);
}

/*
 * Remove the page from the mappings of the processes. The next access gets
 * the page that the VM object has then.
 */
void
pmap_remove_all(vm_page_t m)
{
	vm_pindex_t size;
	int mo;

	if (m->object == NULL ||
	    (mo = object_find_memobj(m->object, &size)) < 0 ||
	    m->pindex >= size)
		return;
	(void)page_host->obj_revoke(mo, IDX_TO_OFF(m->pindex), PAGE_SIZE);
}

/* Remove all pages of a managed device object, also from the mappings. */
void
cdev_mgtdev_pager_free_pages(vm_object_t object)
{
	vm_pindex_t size;
	int mo;

	if ((mo = object_find_memobj(object, &size)) >= 0)
		(void)page_host->obj_revoke(mo, 0, IDX_TO_OFF(size));
	VM_OBJECT_WLOCK(object);
	object_remove_pages(object);
	VM_OBJECT_WUNLOCK(object);
}

/* A request of VM: a process touches page 'offset' of memory object 'mo'. */
void
fbsdkpi_page_fault(int mo, unsigned long long offset, int write)
{
	struct objmo *om;
	vm_object_t object = NULL;
	vm_pindex_t pindex = OFF_TO_IDX(offset);
	vm_page_t m;
	int error = EFAULT;

	mtx_lock(&page_mtx);
	LIST_FOREACH(om, &objmos, link)
		if (om->mo == mo) {
			if (pindex < om->size) {
				object = om->object;
				vm_object_reference(object);
			}
			break;
		}
	mtx_unlock(&page_mtx);
	if (object != NULL) {
		VM_OBJECT_WLOCK(object);
		error = object_page(object, pindex, write ?
		    VM_PROT_READ | VM_PROT_WRITE : VM_PROT_READ, &m);
		VM_OBJECT_WUNLOCK(object);
		if (error == 0)
			error = export_page(mo, pindex, m);
		vm_object_deallocate(object);
	}
	(void)page_host->obj_faulted(mo, offset, error);
}

/* A request of VM: memory object 'mo' can have no mappings. */
void
fbsdkpi_page_unmapped(int mo)
{
	struct objmo *om;
	vm_object_t object = NULL;
	int maps;

	/* The message can come late: ask VM. */
	sx_xlock(&objmo_sx);
	mtx_lock(&page_mtx);
	LIST_FOREACH(om, &objmos, link)
		if (om->mo == mo)
			break;
	mtx_unlock(&page_mtx);
	if (om != NULL && om->held &&
	    page_host->obj_maps(mo, &maps) == 0 && maps == 0) {
		om->held = 0;
		object = om->object;
	}
	sx_xunlock(&objmo_sx);
	vm_object_deallocate(object);
}

void
vm_object_deallocate(vm_object_t object)
{
	struct objmo *om;

	if (object == NULL || atomic_fetchadd_int(&object->ref_count, -1) > 1)
		return;

	if (object->type == OBJT_DEVICE || object->type == OBJT_MGTDEVICE) {
		mtx_lock(&page_mtx);
		if (object->handle != NULL)
			TAILQ_REMOVE(&dev_objects, object, pager_object_list);
		mtx_unlock(&page_mtx);
		if (object->un_pager.devp.ops != NULL &&
		    object->un_pager.devp.handle != NULL)
			object->un_pager.devp.ops->cdev_pg_dtor(
			    object->un_pager.devp.handle);
	}
	VM_OBJECT_WLOCK(object);
	object_remove_pages(object);
	VM_OBJECT_WUNLOCK(object);
	if (object->type == OBJT_SG)
		fbsdkpi_sg_pager_dealloc(object);

	mtx_lock(&page_mtx);
	LIST_FOREACH(om, &objmos, link)
		if (om->object == object)
			break;
	if (om != NULL)
		LIST_REMOVE(om, link);
	mtx_unlock(&page_mtx);
	if (om != NULL) {
		/* The processes that map the memory object keep it. */
		page_host->obj_release(om->mo);
		free(om, M_VMPAGE);
	}
	rw_destroy(&object->lock);
	free(object, M_VMPAGE);
}

/*
 * The device pager (cdev_pager_allocate(9)). An object is found by its
 * handle: all mappings of a device share it.
 */
vm_object_t
cdev_pager_lookup(void *handle)
{
	vm_object_t object;

	mtx_lock(&page_mtx);
	TAILQ_FOREACH(object, &dev_objects, pager_object_list)
		if (object->handle == handle)
			break;
	if (object != NULL)
		vm_object_reference(object);
	mtx_unlock(&page_mtx);
	return (object);
}

vm_object_t
cdev_pager_allocate(void *handle, enum obj_type tp,
    const struct cdev_pager_ops *ops, vm_ooffset_t size, vm_prot_t prot,
    vm_ooffset_t foff, struct ucred *cred)
{
	vm_object_t object;
	vm_pindex_t pindex;
	u_short color;

	if ((tp != OBJT_DEVICE && tp != OBJT_MGTDEVICE) ||
	    (foff & PAGE_MASK) != 0)
		return (NULL);
	size = round_page(size);
	pindex = OFF_TO_IDX(foff) + OFF_TO_IDX(size);
	if (pindex < OFF_TO_IDX(foff))
		return (NULL);
	if ((object = cdev_pager_lookup(handle)) != NULL) {
		VM_OBJECT_WLOCK(object);
		if (pindex > object->size)
			object->size = pindex;
		VM_OBJECT_WUNLOCK(object);
		return (object);
	}
	object = vm_object_allocate(tp, pindex);
	object->un_pager.devp.ops = ops;
	if (ops->cdev_pg_ctor(handle, size, prot, foff, cred, &color) != 0) {
		vm_object_deallocate(object);
		return (NULL);
	}
	object->handle = handle;
	object->un_pager.devp.handle = handle;
	mtx_lock(&page_mtx);
	TAILQ_INSERT_TAIL(&dev_objects, object, pager_object_list);
	mtx_unlock(&page_mtx);
	return (object);
}

/*
 * The pager of a device without d_mmap_single(): d_mmap() gives the
 * physical address of each page.
 */
static int
old_dev_pager_ctor(void *handle, vm_ooffset_t size __unused,
    vm_prot_t prot __unused, vm_ooffset_t foff __unused,
    struct ucred *cred __unused, u_short *color)
{

	dev_ref(handle);
	*color = 0;
	return (0);
}

static void
old_dev_pager_dtor(void *handle)
{

	dev_rel(handle);
}

static int
old_dev_pager_fault(vm_object_t object, vm_ooffset_t offset, int prot,
    vm_page_t *mres)
{
	struct cdev *dev = object->handle;
	vm_memattr_t memattr = object->memattr;
	vm_paddr_t paddr;
	vm_page_t page;
	int error;

	VM_OBJECT_WUNLOCK(object);
	error = dev->si_devsw->d_mmap(dev, offset, &paddr, prot, &memattr);
	VM_OBJECT_WLOCK(object);
	if (error != 0)
		return (VM_PAGER_FAIL);
	if (((*mres)->flags & PG_FICTITIOUS) != 0) {
		page = *mres;
		vm_page_updatefake(page, paddr, memattr);
	} else {
		page = vm_page_getfake(paddr, memattr);
		vm_page_replace(page, object, (*mres)->pindex, *mres);
		*mres = page;
	}
	vm_page_valid(page);
	return (VM_PAGER_OK);
}

const struct cdev_pager_ops fbsdkpi_old_dev_pager_ops = {
	.cdev_pg_ctor	= old_dev_pager_ctor,
	.cdev_pg_dtor	= old_dev_pager_dtor,
	.cdev_pg_fault	= old_dev_pager_fault,
};

/* The physical address of page 'pindex' of an OBJT_SG object. */
static int
sg_pager_paddr(vm_object_t object, vm_pindex_t pindex, vm_paddr_t *pa)
{
	struct sglist *sg = object->handle;
	vm_ooffset_t off = IDX_TO_OFF(pindex);
	int i;

	for (i = 0; i < sg->sg_nseg; i++) {
		if (off < sg->sg_segs[i].ss_len) {
			*pa = sg->sg_segs[i].ss_paddr + off;
			return (0);
		}
		off -= sg->sg_segs[i].ss_len;
	}
	return (EFAULT);
}

/*
 * mmap(2) of a device. Give the page at 'pindex' of the object, with the
 * object locked: the page of the object, or a page from its pager, or a
 * new page.
 */
static int
object_page(vm_object_t object, vm_pindex_t pindex, int prot, vm_page_t *mp)
{
	const struct cdev_pager_ops *ops;
	vm_pindex_t first, last, i;
	vm_page_t m;
	int error;

	if ((m = vm_page_lookup(object, pindex)) != NULL) {
		*mp = m;
		return (0);
	}
	if (object->type == OBJT_SG) {
		vm_paddr_t pa;

		if (sg_pager_paddr(object, pindex, &pa) != 0)
			return (EFAULT);
		m = vm_page_getfake(pa, object->memattr);
		if (vm_page_insert(m, object, pindex) != 0) {
			vm_page_putfake(m);
			return (ENOMEM);
		}
		vm_page_xunbusy(m);
		*mp = m;
		return (0);
	}
	if (object->type != OBJT_DEVICE && object->type != OBJT_MGTDEVICE) {
		*mp = vm_page_grab(object, pindex, VM_ALLOC_NORMAL |
		    VM_ALLOC_ZERO | VM_ALLOC_NOBUSY);
		return (*mp == NULL ? ENOMEM : 0);
	}

	ops = object->un_pager.devp.ops;
	if (ops->cdev_pg_populate != NULL) {
		error = ops->cdev_pg_populate(object, pindex,
		    (prot & VM_PROT_WRITE) != 0 ? VM_PROT_WRITE : VM_PROT_READ,
		    VM_PROT_ALL, &first, &last);
		if (error != VM_PAGER_OK)
			return (EFAULT);
		/* The pager gives the pages busy. */
		for (i = first; i <= last; i++)
			if ((m = vm_page_lookup(object, i)) != NULL &&
			    vm_page_xbusied(m))
				vm_page_xunbusy(m);
		*mp = vm_page_lookup(object, pindex);
		return (*mp == NULL ? EFAULT : 0);
	}

	/* The fault function gets a fictitious page to replace or update. */
	m = vm_page_getfake(0, object->memattr);
	if (vm_page_insert(m, object, pindex) != 0) {
		vm_page_putfake(m);
		return (ENOMEM);
	}
	error = ops->cdev_pg_fault(object, IDX_TO_OFF(pindex), prot, &m);
	if (error != VM_PAGER_OK) {
		if ((m = vm_page_lookup(object, pindex)) != NULL &&
		    vm_page_remove(m))
			vm_page_free(m);
		return (EFAULT);
	}
	if (vm_page_xbusied(m))
		vm_page_xunbusy(m);
	*mp = m;
	return (0);
}

/* Give a page to the memory object 'mo' at 'pindex'. */
static int
export_page(int mo, vm_pindex_t pindex, vm_page_t m)
{
	struct chunk *c;
	vm_page_t cm;
	u_long i;
	int obj;

	mtx_lock(&page_mtx);
	if ((cm = phash_find(m->phys_addr, &c, &i)) == NULL) {
		/* Device memory. */
		mtx_unlock(&page_mtx);
		return (page_host->obj_setphys(mo, IDX_TO_OFF(pindex),
		    m->phys_addr, PAGE_SIZE));
	}
	c->exported[i] = 1;
	obj = c->obj;
	mtx_unlock(&page_mtx);
	return (page_host->obj_link(mo, IDX_TO_OFF(pindex), obj,
	    IDX_TO_OFF(i), PAGE_SIZE));
}

/* The memory object of a VM object, with at least 'size' pages. */
static int
object_memobj(vm_object_t object, vm_pindex_t size, int *mop)
{
	struct objmo *om, *nom;
	int error;

	nom = malloc(sizeof(*nom), M_VMPAGE, M_WAITOK | M_ZERO);
	mtx_lock(&page_mtx);
	LIST_FOREACH(om, &objmos, link)
		if (om->object == object)
			break;
	mtx_unlock(&page_mtx);
	if (om == NULL) {
		if ((error = page_host->obj_create(IDX_TO_OFF(size),
		    &nom->mo)) != 0) {
			free(nom, M_VMPAGE);
			return (error);
		}
		if ((error = page_host->obj_pager(nom->mo)) != 0) {
			page_host->obj_release(nom->mo);
			free(nom, M_VMPAGE);
			return (error);
		}
		nom->object = object;
		nom->size = size;
		mtx_lock(&page_mtx);
		LIST_INSERT_HEAD(&objmos, nom, link);
		mtx_unlock(&page_mtx);
		*mop = nom->mo;
		return (0);
	}
	free(nom, M_VMPAGE);
	if (size > om->size) {
		if ((error = page_host->obj_resize(om->mo,
		    IDX_TO_OFF(size))) != 0)
			return (error);
		om->size = size;
	}
	*mop = om->mo;
	return (0);
}

/*
 * Map device memory into the address space of the shim, with a memory
 * attribute: ioremap(), ioremap_wc() and io_mapping of LinuxKPI. VM maps
 * whole pages; the address keeps the offset of 'pa' in its page.
 */
void *
pmap_mapdev_attr(vm_paddr_t pa, vm_size_t size, int mode)
{
	vm_paddr_t base = trunc_page(pa);
	char *va;
	int cache;

	if (page_host == NULL)
		return (NULL);
	switch (mode) {
	case VM_MEMATTR_WRITE_COMBINING:
		cache = FBSDKPI_CACHE_WC;
		break;
	case VM_MEMATTR_WRITE_BACK:
		cache = FBSDKPI_CACHE_WB;
		break;
	default:
		cache = FBSDKPI_CACHE_UC;
		break;
	}
	va = page_host->phys_map(base, round_page(pa + size) - base, cache);
	if (va == NULL)
		return (NULL);
	return (va + (pa - base));
}

void
pmap_unmapdev(void *va, vm_size_t size)
{
	vm_offset_t base = trunc_page((vm_offset_t)va);

	if (page_host != NULL)
		page_host->phys_unmap((void *)base,
		    round_page((vm_offset_t)va + size) - base);
}

/*
 * Kernel virtual addresses for vmap() of LinuxKPI: kva_alloc(9) reserves
 * an address range with no access, and pmap_qenter(9) maps pages into it.
 * The pages of pmap_qenter() go to a new memory object (as for mmap(2) of
 * a device: export_page()), and VM maps the object at the address in place
 * of the reserved range. The mapping keeps the object, thus the shim
 * releases it at once. pmap_qremove(9) reserves the range again. The
 * memory attribute of the first page is the cache mode of the mapping.
 */
vm_offset_t
kva_alloc(vm_size_t size)
{

	if (page_host == NULL || size == 0)
		return (0);
	return ((vm_offset_t)page_host->kva_reserve(NULL, round_page(size)));
}

void
kva_free(vm_offset_t va, vm_size_t size)
{

	if (page_host != NULL)
		page_host->kva_release((void *)va, round_page(size));
}

void
pmap_qenter(vm_offset_t va, vm_page_t *ma, int count)
{
	int error, i, mo;

	if (page_host == NULL || count <= 0)
		return;
	if ((error = page_host->obj_create(IDX_TO_OFF(count), &mo)) != 0) {
		printf("pmap_qenter: no memory object: %d\n", error);
		return;
	}
	for (i = 0; i < count && error == 0; i++)
		error = export_page(mo, i, ma[i]);
	if (error == 0)
		error = page_host->obj_cache(mo,
		    memattr_cache_mode(ma[0]->md.pat_mode));
	if (error == 0)
		error = page_host->obj_map_at(mo, (void *)va,
		    IDX_TO_OFF(count));
	page_host->obj_release(mo);
	if (error != 0)
		printf("pmap_qenter: %d pages at %#lx: error %d\n", count,
		    (u_long)va, error);
}

void
pmap_qremove(vm_offset_t va, int count)
{

	if (page_host != NULL && count > 0)
		(void)page_host->kva_reserve((void *)va, IDX_TO_OFF(count));
}

/*
 * vm_free_count(9): the free pages of RAM that VM has. A program that is
 * not a service has no page host: it then gives all RAM (physmem).
 *
 * The number is a call to VM. ZFS reads it for each buffer of its cache, so
 * the result stays valid for FREE_COUNT_AGE. Two threads can read the number
 * at the same time: the later one wins.
 */
#define FREE_COUNT_AGE	(10 * SBT_1MS)

u_int
vm_free_count(void)
{

	static u_int count;
	static uint64_t valid_until;
	uint64_t now;

	if (page_host == NULL)
		return ((u_int)physmem);
	now = sbinuptime();
	if (now >= atomic_load_acq_64(&valid_until)) {
		atomic_store_int(&count, (u_int)page_host->free_pages());
		atomic_store_rel_64(&valid_until, now + FREE_COUNT_AGE);
	}
	return (atomic_load_int(&count));
}

/*
 * Map memory of the BIOS area below 1 MB (the shadow of the option ROM of
 * the boot display: vga_pci_map_bios()). VM refuses the mapping if the
 * process may not use the memory: the result is then NULL.
 * pmap_unmapbios() is pmap_unmapdev() (machine/pmap.h).
 */
void *
pmap_mapbios(vm_paddr_t pa, vm_size_t size)
{

	return (pmap_mapdev_attr(pa, size, VM_MEMATTR_WRITE_BACK));
}

/*
 * The cache mode of the mappings of a VM object. VM has write-back,
 * write-combining and uncached mappings: write-through and write-protected
 * memory is write-back in the process.
 */
static int
memattr_cache_mode(vm_memattr_t memattr)
{

	switch (memattr) {
	case VM_MEMATTR_WRITE_COMBINING:
		return (FBSDKPI_CACHE_WC);
	case VM_MEMATTR_UNCACHEABLE:
	case VM_MEMATTR_WEAK_UNCACHEABLE:
		return (FBSDKPI_CACHE_UC);
	default:
		return (FBSDKPI_CACHE_WB);
	}
}

static int
object_cache_mode(vm_object_t object)
{

	return (memattr_cache_mode(object->memattr));
}

/*
 * Give the pages of 'size' bytes of a VM object from 'foff' to the memory
 * object of the VM object, for a mapping into a user process.
 */
static int
object_export(vm_object_t object, vm_ooffset_t foff, vm_size_t size,
    vm_prot_t prot, int *mop)
{
	vm_pindex_t pindex, end;
	vm_page_t m;
	int error, mo;

	if (page_host == NULL || object == NULL)
		return (ENODEV);
	if ((foff & PAGE_MASK) != 0 || size == 0)
		return (EINVAL);
	end = OFF_TO_IDX(foff + round_page(size));
	if ((error = object_memobj(object, end, &mo)) != 0)
		return (error);
	/* VM refuses a new mode while the object has mappings. */
	if ((error = page_host->obj_cache(mo, object_cache_mode(object))) != 0)
		return (error);
	for (pindex = OFF_TO_IDX(foff); pindex < end; pindex++) {
		VM_OBJECT_WLOCK(object);
		error = object_page(object, pindex, prot, &m);
		VM_OBJECT_WUNLOCK(object);
		if (error == 0)
			error = export_page(mo, pindex, m);
		if (error != 0)
			return (error);
	}
	*mop = mo;
	return (0);
}

/*
 * The memory object keeps one reference of the VM object while it has
 * mappings. Give the reference of the caller to the memory object, or drop
 * it if the memory object has one. The caller holds objmo_sx.
 */
static void
object_keep(vm_object_t object)
{
	struct objmo *om;

	sx_assert(&objmo_sx, SA_XLOCKED);
	mtx_lock(&page_mtx);
	LIST_FOREACH(om, &objmos, link)
		if (om->object == object)
			break;
	if (om != NULL && !om->held) {
		om->held = 1;
		object = NULL;
	}
	mtx_unlock(&page_mtx);
	vm_object_deallocate(object);
}

/*
 * The mapping of a VM object into a user process: the end of mmap(2) of a
 * device (devfs, or the file operations of LinuxKPI). The thread runs an
 * mmap request of the character driver (cdev.c): it gets the memory object
 * and the offset. On success the reference of the object goes.
 */
int
vm_mmap_object(vm_map_t map __unused, vm_offset_t *addr __unused,
    vm_size_t size, vm_prot_t prot, vm_prot_t maxprot __unused,
    int flags __unused, vm_object_t object, vm_ooffset_t foff,
    boolean_t writecounting __unused, struct thread *td __unused)
{
	int error, mo;

	if ((error = object_export(object, foff, size, prot, &mo)) != 0)
		return (error);
	sx_xlock(&objmo_sx);
	if ((error = fbsdkpi_cdev_mmap_result(mo, foff)) != 0) {
		sx_xunlock(&objmo_sx);
		return (error);
	}
	object_keep(object);
	sx_xunlock(&objmo_sx);
	return (0);
}

/*
 * vm_map_find(): map a VM object into the user process of the request that
 * the thread runs (for example the GEM mmap ioctl of i915). The process has
 * its own address space, thus 'map' is not used, and VM selects the
 * address. On success the reference of the object goes.
 */
int
vm_map_find(vm_map_t map __unused, vm_object_t object, vm_ooffset_t offset,
    vm_offset_t *addr, vm_size_t length, vm_offset_t max_addr __unused,
    int find_space __unused, vm_prot_t prot, vm_prot_t max __unused,
    int cow __unused)
{
	unsigned long va;
	int error, mo, mprot;

	if (object_export(object, offset, length, prot, &mo) != 0)
		return (KERN_FAILURE);
	mprot = ((prot & VM_PROT_READ) != 0 ? PROT_READ : 0) |
	    ((prot & VM_PROT_WRITE) != 0 ? PROT_WRITE : 0);
	sx_xlock(&objmo_sx);
	error = fbsdkpi_cdev_user_map(mo, offset, round_page(length), mprot,
	    &va);
	if (error != 0) {
		sx_xunlock(&objmo_sx);
		return (error == ENOMEM ? KERN_NO_SPACE : KERN_FAILURE);
	}
	object_keep(object);
	sx_xunlock(&objmo_sx);
	*addr = va;
	return (KERN_SUCCESS);
}
