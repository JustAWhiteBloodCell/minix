/* This file is concerned with allocating and freeing arbitrary-size blocks of
 * physical memory.
 */

#define _SYSTEM 1

#include <minix/com.h>
#include <minix/callnr.h>
#include <minix/type.h>
#include <minix/config.h>
#include <minix/const.h>
#include <minix/sysutil.h>
#include <minix/syslib.h>
#include <minix/debug.h>
#include <minix/bitmap.h>

#include <sys/mman.h>

#include <limits.h>
#include <string.h>
#include <errno.h>
#include <assert.h>
#include <memory.h>

#include "vm.h"
#include "proto.h"
#include "util.h"
#include "glo.h"
#include "sanitycheck.h"
#include "memlist.h"
#include "pt.h"
#include "vmthread.h"

/* The most physical pages that VM can manage. The bitmap has a bit for each
 * page, and page_limit is the number of pages up to the end of memory.
 */
#if defined(__x86_64__)
#define NUMBER_PHYSICAL_PAGES (int)(X86_64_PHYS_MEM_MAX/VM_PAGE_SIZE)
#else
#define NUMBER_PHYSICAL_PAGES (int)(0x100000000ULL/VM_PAGE_SIZE)
#endif
#define PAGE_BITMAP_CHUNKS BITMAP_CHUNKS(NUMBER_PHYSICAL_PAGES)
#define LOWER4G_PAGES (int)(0x100000000ULL/VM_PAGE_SIZE)
static int page_limit;
static bitchunk_t free_pages_bitmap[PAGE_BITMAP_CHUNKS];
#define PAGE_CACHE_MAX 10000
static int free_page_cache[PAGE_CACHE_MAX];
static int free_page_cache_size = 0;

/* Used for sanity check. */
static phys_bytes mem_low, mem_high;

/* The page functions use page numbers of type phys_clicks, and NO_MEM for
 * no page. NO_MEM must keep its value through each assignment.
 */
static void free_pages(phys_clicks pageno, int pages);
static void free_pages_now(phys_clicks pageno, int pages);
static int limbo_wait(void);
static phys_clicks alloc_pages(int pages, int flags, phys_clicks limit);
static phys_clicks take_pages(int pages, int flags, phys_clicks limit);

/* The grace period of freed pages. The kernel copies to a process through
 * the page table of the process in memory, on any CPU (see
 * lin_lin_copy()). A copy that found page P before VM removed P from the
 * page table can still write into P after VM frees P. VM clears and copies
 * pages through its direct map, without a kernel call, so it must not give
 * P to a new user before such a copy ends. Each copy runs in the kernel
 * with the big kernel lock (BKL). A kernel call takes the BKL in exclusive
 * mode, which waits until all other holders of the BKL have left the
 * kernel. Thus all copies that can write into P have ended when a kernel
 * call of VM that started after the free returns. An IPC (for example the
 * receive of VM) does not give this: the kernel can do IPC in shared mode.
 *
 * A freed page waits in the limbo list with the kernel call count of VM
 * at the free (kernel_call_count, libsys). alloc_limbo_release() makes
 * free the entries that a later kernel call ended. limbo_wait() makes a
 * kernel call to make free all entries when VM needs the pages at once.
 *
 * This rule is about one thread: a kernel call of a different thread in shared
 * mode can start before the free and end after it. Thus a page that a thread
 * frees in shared mode gets its count when the next thread enters exclusive
 * mode (alloc_limbo_stamp()). At that time no other thread is in a kernel call.
 */
#define LIMBO_MAX	16384
static struct {
	phys_clicks base;
	int pages;
	unsigned int calls;	/* kernel_call_count at the free */
} limbo[LIMBO_MAX];
static int limbo_count;		/* entries in limbo[] */
static int limbo_pages;		/* pages in limbo[] */
static int limbo_shared;	/* entries at the end of limbo[] with no count */

/* The lock of the free pages and of the limbo list. */
static struct vm_spin page_lock;

/* The free pages and the free limbo entries that VM must have before a thread
 * handles a page fault in shared mode, because in this mode it cannot wait for
 * pages. A page fault uses at most a page, 2 slabs and 3 page tables, and frees
 * less.
 */
#define SHARED_PAGES	(8 * VM_THREADS_MAX)

/* The free pages and the free limbo entries that the larger requests in shared
 * mode hold (alloc_shared_hold()).
 */
static int held_pages, held_frees;

/* Memory reserve. User processes cannot allocate the last free pages, so
 * that system processes (servers and drivers) get the memory for their page
 * faults when a user process has used all other memory. VM checks the reserve
 * for an allocation for a user process: the target of a page fault or of a
 * memory request, the caller of a VM call, and the child of a fork. The
 * pages of VM itself (PAF_RESERVE) can always use the reserve.
 */
#define RESERVE_FRACTION	64	/* reserve 1/64 of the memory, */
#define RESERVE_MIN		256	/* but at least 1 MB */
#define RESERVE_MAX		4096	/* and at most 16 MB */
static int free_page_count;		/* free pages in the bitmap */
static int reserve_pages;		/* pages for system processes only */

/*===========================================================================*
 *				alloc_set_user				     *
 *===========================================================================*/
void alloc_set_user(int user)
{
/* Set whether the next allocations are for a user process. */
  vm_self()->vt_alloc_user = user;
}

/*===========================================================================*
 *				alloc_user_pages			     *
 *===========================================================================*/
int alloc_user_pages(void)
{
/* Return the free pages that a user process can get (not the reserve). */
  return free_page_count - reserve_pages;
}

/*===========================================================================*
 *				alloc_reserve_pages			     *
 *===========================================================================*/
int alloc_reserve_pages(void)
{
  return reserve_pages;
}

#if SANITYCHECKS
struct {
	int used;
	const char *file;
	int line;
} pagemap[NUMBER_PHYSICAL_PAGES];
#endif

#define page_isfree(i) GET_BIT(free_pages_bitmap, i)

#define RESERVEDMAGIC		0x6e4c74d5
#define MAXRESERVEDPAGES	300
#define MAXRESERVEDQUEUES	 15

static struct reserved_pages {
	struct reserved_pages *next;	/* next in use */
	int max_available;	/* queue depth use, 0 if not in use at all */
	int npages;		/* number of consecutive pages */
	int mappedin;		/* must reserved pages also be mapped? */
	int n_available;	/* number of queue entries */
	int allocflags;		/* allocflags for alloc_mem */
	struct reserved_pageslot {
		phys_bytes	phys;
		void		*vir;
	} slots[MAXRESERVEDPAGES];
	u32_t magic;
} reservedqueues[MAXRESERVEDQUEUES], *first_reserved_inuse = NULL;

int missing_spares = 0;

static void sanitycheck_queues(void)
{
	struct reserved_pages *mrq;
	int m = 0;

	for(mrq = first_reserved_inuse; mrq; mrq = mrq->next) {
		assert(mrq->max_available > 0);
		assert(mrq->max_available >= mrq->n_available);
		m += mrq->max_available - mrq->n_available;
	}

	assert(m == missing_spares);
}

static void sanitycheck_rq(struct reserved_pages *rq)
{
	assert(rq->magic == RESERVEDMAGIC);
	assert(rq->n_available >= 0);
	assert(rq->n_available <= MAXRESERVEDPAGES);
	assert(rq->n_available <= rq->max_available);

	sanitycheck_queues();
}

void *reservedqueue_new(int max_available, int npages, int mapped, int allocflags)
{
	int r;
	struct reserved_pages *rq;

	assert(max_available > 0);
	assert(max_available < MAXRESERVEDPAGES);
	assert(npages > 0);
	assert(npages < 10);

	for(r = 0; r < MAXRESERVEDQUEUES; r++)
		if(!reservedqueues[r].max_available)
			break;

	if(r >= MAXRESERVEDQUEUES) {
		printf("VM: %d reserved queues in use\n", MAXRESERVEDQUEUES);
		return NULL;
	}

	rq = &reservedqueues[r];

	memset(rq, 0, sizeof(*rq));
	rq->next = first_reserved_inuse;
	first_reserved_inuse = rq;

	rq->max_available = max_available;
	rq->npages = npages;
	rq->mappedin = mapped;
	rq->allocflags = allocflags;
	rq->magic = RESERVEDMAGIC;

	missing_spares += max_available;

	return rq;
}

static void
reservedqueue_fillslot(struct reserved_pages *rq,
	struct reserved_pageslot *rps, phys_bytes ph, void *vir)
{
	rps->phys = ph;
	rps->vir = vir;
	assert(missing_spares > 0);
	if(rq->mappedin) assert(vir);
	missing_spares--;
	rq->n_available++;
}

static int
reservedqueue_addslot(struct reserved_pages *rq)
{
	phys_bytes cl, cl_addr;
	void *vir;
	struct reserved_pageslot *rps;

	sanitycheck_rq(rq);

	if((cl = alloc_mem(rq->npages, rq->allocflags)) == NO_MEM)
		return ENOMEM;

	cl_addr = CLICK2ABS(cl);

	vir = NULL;

	if(rq->mappedin) {
		if(!(vir = vm_mappages(cl_addr, rq->npages))) {
			free_mem(cl, rq->npages);
			printf("reservedqueue_addslot: vm_mappages failed\n");
			return ENOMEM;
		}
	}

	rps = &rq->slots[rq->n_available];

	reservedqueue_fillslot(rq, rps, cl_addr, vir);

	return OK;
}

void reservedqueue_add(void *rq_v, void *vir, phys_bytes ph)
{
	struct reserved_pages *rq = rq_v;
	struct reserved_pageslot *rps;

	sanitycheck_rq(rq);

	rps = &rq->slots[rq->n_available];

	reservedqueue_fillslot(rq, rps, ph, vir);
}

static int reservedqueue_fill(void *rq_v)
{
	struct reserved_pages *rq = rq_v;
	int r;

	sanitycheck_rq(rq);

	while(rq->n_available < rq->max_available)
		if((r=reservedqueue_addslot(rq)) != OK)
			return r;

	return OK;
}

int
reservedqueue_alloc(void *rq_v, phys_bytes *ph, void **vir)
{
	struct reserved_pages *rq = rq_v;
	struct reserved_pageslot *rps;

	sanitycheck_rq(rq);

	if(rq->n_available < 1) return ENOMEM;

	rq->n_available--;
	missing_spares++;
	rps = &rq->slots[rq->n_available];

	*ph = rps->phys;
	*vir = rps->vir;

	sanitycheck_rq(rq);

	return OK;
}

void alloc_cycle(void)
{
	struct reserved_pages *rq;
	sanitycheck_queues();
	for(rq = first_reserved_inuse; rq && missing_spares > 0; rq = rq->next) {
		sanitycheck_rq(rq);
		reservedqueue_fill(rq);
		sanitycheck_rq(rq);
	}
	sanitycheck_queues();
}

/*===========================================================================*
 *				alloc_mem				     *
 *===========================================================================*/
phys_clicks alloc_mem(phys_clicks clicks, u32_t memflags)
{
	return alloc_mem_below(clicks, memflags, NO_MEM);
}

/*===========================================================================*
 *				alloc_mem_below				     *
 *===========================================================================*/
phys_clicks alloc_mem_below(phys_clicks clicks, u32_t memflags,
	phys_clicks limit)
{
/* Allocate a block of memory from the free list using first fit. The block
 * consists of a sequence of contiguous bytes, whose length in clicks is
 * given by 'clicks'.  A pointer to the block is returned.  The block is
 * always on a click boundary.  This procedure is called when memory is
 * needed for FORK or EXEC.
 */
  phys_clicks mem = NO_MEM, align_clicks = 0;

  if(memflags & PAF_ALIGN64K) {
  	align_clicks = (64 * 1024) / CLICK_SIZE;
	clicks += align_clicks;
  } else if(memflags & PAF_ALIGN16K) {
	align_clicks = (16 * 1024) / CLICK_SIZE;
	clicks += align_clicks;
  }

  do {
	if (vm_self()->vt_alloc_user && !(memflags & PAF_RESERVE) &&
	    free_page_count - (int) clicks < reserve_pages)
		mem = NO_MEM;	/* only system processes use the reserve */
	else
		mem = alloc_pages(clicks, memflags, limit);
  } while(mem == NO_MEM && !vm_self()->vt_shared &&
      (limbo_wait() > 0 || cache_freepages(clicks) > 0));

  if(mem == NO_MEM)
  	return mem;

  if(align_clicks) {
  	phys_clicks o;
  	o = mem % align_clicks;
  	if(o > 0) {
  		phys_clicks e;
  		e = align_clicks - o;
	  	free_mem(mem, e);
	  	mem += e;
	}
  }

  return mem;
}

void mem_add_total_pages(int pages)
{
	total_pages += pages;
}

/*===========================================================================*
 *				free_mem				     *
 *===========================================================================*/
void free_mem(phys_clicks base, phys_clicks clicks)
{
/* Return a block of free memory to the hole list.  The parameters tell where
 * the block starts in physical memory and how big it is.  The block is added
 * to the hole list.  If it is contiguous with an existing hole on either end,
 * it is merged with the hole or holes.
 */
  if (clicks == 0) return;

  assert(CLICK_SIZE == VM_PAGE_SIZE);
  free_pages(base, clicks);
  return;
}

/*===========================================================================*
 *				mem_init				     *
 *===========================================================================*/
void mem_init(struct memory *chunks)
{
/* Initialize hole lists.  There are two lists: 'hole_head' points to a linked
 * list of all the holes (unused memory) in the system; 'free_slots' points to
 * a linked list of table entries that are not in use.  Initially, the former
 * list has one entry for each chunk of physical memory, and the second
 * list links together the remaining table slots.  As memory becomes more
 * fragmented in the course of time (i.e., the initial big holes break up into
 * smaller holes), new table slots are needed to represent them.  These slots
 * are taken from the list headed by 'free_slots'.
 */
  int i, first = 0;

  total_pages = 0;

  memset(free_pages_bitmap, 0, sizeof(free_pages_bitmap));

  /* Use the chunks of physical memory to allocate holes. */
  for (i=NR_MEMS-1; i>=0; i--) {
  	if (chunks[i].size > 0) {
		phys_bytes from = CLICK2ABS(chunks[i].base),
			to = CLICK2ABS(chunks[i].base+chunks[i].size)-1;
		if(first || from < mem_low) mem_low = from;
		if(first || to > mem_high) mem_high = to;
		assert(chunks[i].base + chunks[i].size <= NUMBER_PHYSICAL_PAGES);
		if(chunks[i].base + chunks[i].size > page_limit)
			page_limit = chunks[i].base + chunks[i].size;
		free_mem(chunks[i].base, chunks[i].size);
		total_pages += chunks[i].size;
		first = 0;
	}
  }

  reserve_pages = MIN(MAX(total_pages / RESERVE_FRACTION, RESERVE_MIN),
	RESERVE_MAX);
}

#if SANITYCHECKS
void mem_sanitycheck(const char *file, int line)
{
	int i;
	for(i = 0; i < page_limit; i++) {
		if(!page_isfree(i)) continue;
		MYASSERT(usedpages_add((phys_bytes)i * VM_PAGE_SIZE, VM_PAGE_SIZE) == OK);
	}
}
#endif

/*
 * Give the number of free ranges, the free pages and the size of the largest
 * free range. Services ask often (the buffer caches of UFS and ZFS, for each
 * new buffer): the scan takes a full chunk of the bitmap at a time, and the
 * number of free pages comes from the counter.
 */
void memstats(int *nodes, int *pages, int *largest)
{
	const bitchunk_t all = ~(bitchunk_t) 0;
	bitchunk_t chunk;
	const int bits = (int) BITCHUNK_BITS;
	int c, i, end, run = 0;

	*nodes = 0;
	*largest = 0;

	for(c = 0; c * bits < page_limit; c++) {
		chunk = free_pages_bitmap[c];
		end = MIN((c + 1) * bits, page_limit);
		if(chunk == 0) {
			if(run > *largest)
				*largest = run;
			run = 0;
			continue;
		}
		if(chunk == all && end == (c + 1) * bits) {
			if(run == 0)
				(*nodes)++;
			run += bits;
			continue;
		}
		for(i = c * bits; i < end; i++) {
			if(page_isfree(i)) {
				if(run == 0)
					(*nodes)++;
				run++;
			} else {
				if(run > *largest)
					*largest = run;
				run = 0;
			}
		}
	}
	if(run > *largest)
		*largest = run;

	*pages = mem_free_pages();
}

/*
 * Give the free pages. The next kernel call makes the pages of the limbo
 * free.
 */
int mem_free_pages(void)
{
	return free_page_count + limbo_pages;
}

static phys_clicks findbit(int low, int startscan, int pages, int memflags,
	int *len)
{
	int run_length = 0, i;
	int freerange_start = startscan;

	for(i = startscan; i >= low; i--) {
		if(!page_isfree(i)) {
			int pi;
			int chunk = i/BITCHUNK_BITS, moved = 0;
			run_length = 0;
			pi = i;
			while(chunk > 0 &&
			   !MAP_CHUNK(free_pages_bitmap, chunk*BITCHUNK_BITS)) {
				chunk--;
				moved = 1;
			}
			if(moved) { i = chunk * BITCHUNK_BITS + BITCHUNK_BITS; }
			continue;
		}
		if(!run_length) { freerange_start = i; run_length = 1; }
		else { freerange_start--; run_length++; }
		assert(run_length <= pages);
		if(run_length == pages) {
			/* good block found! */
			*len = run_length;
			return freerange_start;
		}
	}

	return NO_MEM;
}

/*===========================================================================*
 *				alloc_pages				     *
 *===========================================================================*/
static phys_clicks alloc_pages(int pages, int memflags, phys_clicks limit)
{
	phys_clicks mem;

	vm_spin_lock(&page_lock);
	mem = take_pages(pages, memflags, limit);
	vm_spin_unlock(&page_lock);

	if(mem != NO_MEM && (memflags & PAF_CLEAR))
		phys_clear((phys_bytes) CLICK_SIZE*mem, VM_PAGE_SIZE*pages);

	return mem;
}

/*===========================================================================*
 *				take_pages				     *
 *===========================================================================*/
static phys_clicks take_pages(int pages, int memflags, phys_clicks limit)
{
/* Take 'pages' pages below page 'limit' and below the limit of the
 * PAF_LOWER* flags. Other requests take memory below 16 MB only when there is
 * no other free memory: ISA DMA (floppy, for example) can only use that
 * memory, and the scan from high to low memory comes to it in time.
 */
	phys_clicks boundary16 = 16 * 1024 * 1024 / VM_PAGE_SIZE;
	phys_clicks boundary1  =  1 * 1024 * 1024 / VM_PAGE_SIZE;
	phys_clicks mem = NO_MEM, i;	/* page number */
	int maxpage = page_limit - 1;
	int low = 0;			/* lowest page of the first scans */
	static int lastscan = -1;
	int startscan, run_length;

	if(limit == 0)
		return NO_MEM;
	if(memflags & PAF_LOWER16MB)
		maxpage = boundary16 - 1;
	else if(memflags & PAF_LOWER1MB)
		maxpage = boundary1 - 1;
	else if(memflags & PAF_LOWER4GB)
		maxpage = MIN(LOWER4G_PAGES, page_limit) - 1;
	else if(limit < (phys_clicks) page_limit) {
		/* The limit applies below. */
	} else {
		/* no position restrictions: check page cache */
		if(pages == 1) {
			while(free_page_cache_size > 0) {
				i = free_page_cache[free_page_cache_size-1];
				if(page_isfree(i) && i >= boundary16) {
					free_page_cache_size--;
					mem = i;
					assert(mem != NO_MEM);
					run_length = 1;
					break;
				}
				free_page_cache_size--;
			}
		}
	}

	if(limit <= (phys_clicks) maxpage)
		maxpage = limit - 1;
	if(!(memflags & (PAF_LOWER16MB | PAF_LOWER1MB)) &&
	    maxpage >= (int) boundary16)
		low = boundary16;

	if(lastscan < maxpage && lastscan >= low)
		startscan = lastscan;
	else	startscan = maxpage;

	if(mem == NO_MEM)
		mem = findbit(low, startscan, pages, memflags, &run_length);
	if(mem == NO_MEM)
		mem = findbit(low, maxpage, pages, memflags, &run_length);
	if(mem == NO_MEM && low > 0)
		mem = findbit(0, maxpage, pages, memflags, &run_length);
	if(mem == NO_MEM)
		return NO_MEM;

	/* remember for next time */
	lastscan = mem;

	for(i = mem; i < mem + pages; i++) {
		UNSET_BIT(free_pages_bitmap, i);
	}
	free_page_count -= pages;

	return mem;
}

/*===========================================================================*
 *				free_pages				     *
 *===========================================================================*/
static void free_pages(phys_clicks pageno, int npages)
{
/* Put the pages in the limbo list (see the grace period above). */
	int shared = vm_self()->vt_shared;

	vm_spin_lock(&page_lock);
	if (limbo_count == LIMBO_MAX) {
		assert(!shared);	/* see alloc_shared_hold() */
		limbo_wait();
	}
	limbo[limbo_count].base = pageno;
	limbo[limbo_count].pages = npages;
	limbo[limbo_count].calls = kernel_call_count;
	limbo_count++;
	limbo_pages += npages;
	if (shared)
		limbo_shared++;
	vm_spin_unlock(&page_lock);
}

/*===========================================================================*
 *				alloc_limbo_stamp			     *
 *===========================================================================*/
void alloc_limbo_stamp(void)
{
/* A thread has entered exclusive mode: give the pages that threads freed in
 * shared mode their kernel call count.
 */
	for (; limbo_shared > 0; limbo_shared--)
		limbo[limbo_count - limbo_shared].calls = kernel_call_count;
}

/*===========================================================================*
 *				alloc_shared_ok				     *
 *===========================================================================*/
int alloc_shared_ok(void)
{
/* Tell if there are sufficient pages for a page fault in shared mode. All
 * threads can ask at the same time, before one of them takes a page.
 */
	return free_page_count >= reserve_pages + SHARED_PAGES + held_pages &&
	    limbo_count + held_frees <= LIMBO_MAX - SHARED_PAGES;
}

/*===========================================================================*
 *				alloc_shared_hold			     *
 *===========================================================================*/
int alloc_shared_hold(int pages, int frees)
{
/* Before a request in shared mode that can use more than a page fault: hold
 * 'pages' free pages, and the limbo entries for 'frees' pages that the request
 * can free. Return FALSE if there are too few. 'frees' is a limit: free_pages()
 * cannot wait in shared mode. 'pages' can be an estimate, because an allocation
 * can fail.
 */
	int ok;

	vm_spin_lock(&page_lock);
	held_pages += pages;
	held_frees += frees;
	if (!(ok = alloc_shared_ok())) {
		held_pages -= pages;
		held_frees -= frees;
	}
	vm_spin_unlock(&page_lock);
	return ok;
}

/*===========================================================================*
 *				alloc_shared_drop			     *
 *===========================================================================*/
void alloc_shared_drop(int pages, int frees)
{
/* The request has ended: end its hold. */
	vm_spin_lock(&page_lock);
	held_pages -= pages;
	held_frees -= frees;
	vm_spin_unlock(&page_lock);
}

/*===========================================================================*
 *				alloc_limbo_release			     *
 *===========================================================================*/
void alloc_limbo_release(void)
{
/* Make free the pages of the limbo list that a kernel call of VM after the
 * free has ended. The entries are in the order of their frees, thus those
 * entries come first.
 */
	int i, n;

	for (n = 0; n < limbo_count && limbo[n].calls != kernel_call_count; n++)
		;
	if (n == 0)
		return;
	for (i = 0; i < n; i++) {
		free_pages_now(limbo[i].base, limbo[i].pages);
		limbo_pages -= limbo[i].pages;
	}
	memmove(&limbo[0], &limbo[n], (limbo_count - n) * sizeof(limbo[0]));
	limbo_count -= n;
}

/*===========================================================================*
 *				limbo_wait				     *
 *===========================================================================*/
static int limbo_wait(void)
{
/* Enter the kernel to end the grace period of the pages of the limbo list,
 * and make them free. Return the number of pages.
 */
	int pages = limbo_pages;

	if (pages == 0)
		return 0;
	if (sys_times(SELF, NULL, NULL, NULL, NULL) != OK)
		panic("limbo_wait: sys_times failed");
	alloc_limbo_release();
	return pages;
}

/*===========================================================================*
 *				phys_clear				     *
 *===========================================================================*/
void phys_clear(phys_bytes addr, phys_bytes len)
{
/* Clear physical memory that VM owns. */
#if defined(__x86_64__)
	memset(DMAP(addr), 0, len);
#else
	int s;

	if ((s = sys_memset(NONE, 0, addr, len)) != OK)
		panic("phys_clear: sys_memset failed: %d", s);
#endif
}

/*===========================================================================*
 *				phys_copy_vm				     *
 *===========================================================================*/
void phys_copy_vm(phys_bytes src, phys_bytes dst, phys_bytes len)
{
/* Copy physical memory to physical memory that VM owns. */
#if defined(__x86_64__)
	memcpy(DMAP(dst), DMAP(src), len);
#else
	if (sys_abscopy(src, dst, len) != OK)
		panic("phys_copy_vm: sys_abscopy failed");
#endif
}

/*===========================================================================*
 *				free_pages_now				     *
 *===========================================================================*/
static void free_pages_now(phys_clicks pageno, int npages)
{
	int i, lim = pageno + npages - 1;

#if JUNKFREE
       if(sys_memset(NONE, 0xa5a5a5a5, (phys_bytes) VM_PAGE_SIZE * pageno,
               VM_PAGE_SIZE * npages) != OK)
                       panic("free_pages: sys_memset failed");
#endif

	free_page_count += npages;
	for(i = pageno; i <= lim; i++) {
		SET_BIT(free_pages_bitmap, i);
		if(free_page_cache_size < PAGE_CACHE_MAX) {
			free_page_cache[free_page_cache_size++] = i;
		}
	}
}

/*===========================================================================*
 *				printmemstats				     *
 *===========================================================================*/
void printmemstats(void)
{
	int nodes, pages, largest;
        memstats(&nodes, &pages, &largest);
        printf("%d blocks, %d pages (%lukB) free, largest %d pages (%lukB)\n",
                nodes, pages, (unsigned long) pages * (VM_PAGE_SIZE/1024),
		largest, (unsigned long) largest * (VM_PAGE_SIZE/1024));
}


#if SANITYCHECKS

/*===========================================================================*
 *				usedpages_reset				     *
 *===========================================================================*/
void usedpages_reset(void)
{
	memset(pagemap, 0, sizeof(pagemap));
}

/*===========================================================================*
 *				usedpages_add				     *
 *===========================================================================*/
int usedpages_add_f(phys_bytes addr, phys_bytes len, const char *file, int line)
{
	u32_t pagestart, pages;

	if(!incheck)
		return OK;

	assert(!(addr % VM_PAGE_SIZE));
	assert(!(len % VM_PAGE_SIZE));
	assert(len > 0);

	pagestart = addr / VM_PAGE_SIZE;
	pages = len / VM_PAGE_SIZE;

	while(pages > 0) {
		phys_bytes thisaddr;
		assert(pagestart > 0);
		assert(pagestart < NUMBER_PHYSICAL_PAGES);
		thisaddr = (phys_bytes)pagestart * VM_PAGE_SIZE;
		assert(pagestart < NUMBER_PHYSICAL_PAGES);
		if(pagemap[pagestart].used) {
			static int warnings = 0;
			if(warnings++ < 100)
				printf("%s:%d: usedpages_add: addr 0x%lx reused, first %s:%d\n",
					file, line, thisaddr, pagemap[pagestart].file, pagemap[pagestart].line);
			util_stacktrace();
			return EFAULT;
		}
		pagemap[pagestart].used = 1;
		pagemap[pagestart].file = file;
		pagemap[pagestart].line = line;
		pages--;
		pagestart++;
	}

	return OK;
}

#endif

