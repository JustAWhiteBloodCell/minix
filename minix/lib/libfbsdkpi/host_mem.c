/*
 * The kernel memory of libfbsdkpi: the memory of malloc(9),
 * contigmalloc(9) and the UMA zones.
 *
 * Kernel memory is wired, and drivers give the physical address of a
 * buffer from malloc(9) to a device (vtophys()). Thus:
 *   - All memory comes from mmap() with MAP_PREALLOC: VM allocates the
 *     pages at once and does not move them.
 *   - A block of at most one page has a size class: a power of two from
 *     MINSIZE to PAGE_SIZE. A block starts at a multiple of its class
 *     size in a page of its class, thus it is in one page and is
 *     physically contiguous. Each page of a class has its own list of
 *     free blocks. When all blocks of a page are free, the page goes back
 *     to VM, except EMPTY_KEEP empty pages of each class: the caches of
 *     ZFS (the ARC) and of the drivers give their memory back to the
 *     programs.
 *   - A larger block has its own pages (KP_LARGE). They are not
 *     physically contiguous, as in FreeBSD.
 *   - Contiguous memory (KP_CONTIG) comes from mmap() with MAP_CONTIG.
 * A table of pages gives the kind of each page, thus free() and the size
 * functions work for all kinds of blocks.
 */
#include <sys/mman.h>

#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "fbsdkpi_host.h"

#define PAGE_SHIFT	12
#define PAGE_SIZE	(1UL << PAGE_SHIFT)
#define MINSHIFT	4
#define MINSIZE		(1UL << MINSHIFT)
#define NCLASSES	(PAGE_SHIFT - MINSHIFT + 1)
#define CHUNK_PAGES	16		/* the pages that a class gets at once */
#define EMPTY_KEEP	16		/* the empty pages that a class keeps */
#define NBUCKETS	1024

enum { KP_LARGE = -1, KP_CONTIG = -2 };

/* A page of a size class, or the first page of a large block. */
struct kpage {
	struct kpage	*next;		/* in the hash bucket */
	uintptr_t	 va;
	unsigned long	 size;		/* KP_LARGE, KP_CONTIG: the length */
	int		 kind;		/* the size class, or KP_* */
	/* A page of a size class: */
	struct kpage	*cnext, *cprev;	/* in the list of free pages */
	void		*free;		/* the free blocks of the page */
	unsigned int	 used;		/* the blocks that are allocated */
};

/*
 * The pages of a size class that have free blocks, and the number of
 * pages of the list that are empty.
 */
struct kclass {
	struct kpage	*pages;
	unsigned int	 empty;
};

void *(*fbsdkpi_host_contig_pages)(unsigned long size,
    unsigned long long high, int align64k);

static pthread_mutex_t kmem_lock = PTHREAD_MUTEX_INITIALIZER;
static struct kpage *kpages[NBUCKETS];
static struct kclass classes[NCLASSES];

static unsigned
bucket(uintptr_t va)
{

	return (va >> PAGE_SHIFT) % NBUCKETS;
}

static struct kpage *
kpage_find(uintptr_t va)
{
	struct kpage *kp;

	va &= ~(PAGE_SIZE - 1);
	for (kp = kpages[bucket(va)]; kp != NULL; kp = kp->next)
		if (kp->va == va)
			return kp;
	return NULL;
}

static struct kpage *
kpage_add(uintptr_t va, unsigned long size, int kind)
{
	struct kpage *kp;

	if ((kp = calloc(1, sizeof(*kp))) == NULL)
		return NULL;
	kp->va = va;
	kp->size = size;
	kp->kind = kind;
	kp->next = kpages[bucket(va)];
	kpages[bucket(va)] = kp;
	return kp;
}

static void
kpage_remove(struct kpage *kp)
{
	struct kpage **pp;

	for (pp = &kpages[bucket(kp->va)]; *pp != kp; pp = &(*pp)->next)
		;
	*pp = kp->next;
	free(kp);
}

static unsigned long
round_page(unsigned long size)
{

	return (size + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1);
}

static void *
map_pages(unsigned long size, int flags)
{
	void *va;

	va = mmap(NULL, size, PROT_READ | PROT_WRITE,
	    MAP_ANON | MAP_PRIVATE | MAP_PREALLOC | flags, -1, 0);
	return va == MAP_FAILED ? NULL : va;
}

static void
class_insert(struct kclass *kc, struct kpage *kp)
{

	kp->cprev = NULL;
	kp->cnext = kc->pages;
	if (kc->pages != NULL)
		kc->pages->cprev = kp;
	kc->pages = kp;
}

static void
class_remove(struct kclass *kc, struct kpage *kp)
{

	if (kp->cprev != NULL)
		kp->cprev->cnext = kp->cnext;
	else
		kc->pages = kp->cnext;
	if (kp->cnext != NULL)
		kp->cnext->cprev = kp->cprev;
}

/* Give the size class pages of new memory. */
static int
class_refill(int cls)
{
	unsigned long csize = MINSIZE << cls, off;
	struct kpage *kp;
	uintptr_t va;
	int i;

	if ((va = (uintptr_t)map_pages(CHUNK_PAGES * PAGE_SIZE, 0)) == 0)
		return -1;
	for (i = 0; i < CHUNK_PAGES; i++) {
		if ((kp = kpage_add(va + i * PAGE_SIZE, csize, cls)) == NULL) {
			munmap((void *)(va + i * PAGE_SIZE),
			    (CHUNK_PAGES - i) * PAGE_SIZE);
			break;
		}
		for (off = PAGE_SIZE; off > 0; off -= csize) {
			*(void **)(kp->va + off - csize) = kp->free;
			kp->free = (void *)(kp->va + off - csize);
		}
		class_insert(&classes[cls], kp);
		classes[cls].empty++;
	}
	return i > 0 ? 0 : -1;
}

static void *
alloc_small(unsigned long size)
{
	struct kclass *kc;
	struct kpage *kp;
	void *p;
	int cls = 0;

	while ((MINSIZE << cls) < size)
		cls++;
	kc = &classes[cls];
	pthread_mutex_lock(&kmem_lock);
	if (kc->pages == NULL && class_refill(cls) != 0) {
		pthread_mutex_unlock(&kmem_lock);
		return NULL;
	}
	kp = kc->pages;
	p = kp->free;
	kp->free = *(void **)p;
	if (kp->used++ == 0)
		kc->empty--;
	if (kp->free == NULL)
		class_remove(kc, kp);
	pthread_mutex_unlock(&kmem_lock);
	return p;
}

/*
 * Put a block of a size class back into its page. Return the page if VM
 * must get it back: it is empty, and its class has EMPTY_KEEP empty pages.
 * kmem_lock is held.
 */
static void *
free_small(struct kpage *kp, void *p)
{
	struct kclass *kc = &classes[kp->kind];
	void *va;

	if (kp->free == NULL)
		class_insert(kc, kp);
	*(void **)p = kp->free;
	kp->free = p;
	if (--kp->used != 0)
		return NULL;
	if (kc->empty < EMPTY_KEEP) {
		kc->empty++;
		return NULL;
	}
	class_remove(kc, kp);
	va = (void *)kp->va;
	kpage_remove(kp);
	return va;
}

/* Record pages at 'va' as a block of kind 'kind'. */
static void *
add_pages(void *va, unsigned long size, int kind)
{
	int r;

	pthread_mutex_lock(&kmem_lock);
	r = kpage_add((uintptr_t)va, size, kind) == NULL;
	pthread_mutex_unlock(&kmem_lock);
	if (r) {
		munmap(va, size);
		return NULL;
	}
	return va;
}

static void *
alloc_pages(unsigned long size, int kind, int flags)
{
	void *va;

	size = round_page(size);
	if ((va = map_pages(size, flags)) == NULL)
		return NULL;
	return add_pages(va, size, kind);
}

void *
fbsdkpi_host_alloc(unsigned long size, int zero)
{
	void *p;

	/* malloc(9) gives memory for a size of 0. */
	if (size == 0)
		size = 1;
	if (size > PAGE_SIZE)
		/* mmap() gives zeroed memory. */
		return alloc_pages(size, KP_LARGE, 0);
	if ((p = alloc_small(size)) != NULL && zero)
		memset(p, 0, size);
	return p;
}

void *
fbsdkpi_host_alloc_contig(unsigned long size, unsigned long long high,
    unsigned long align, unsigned long long boundary)
{
	unsigned long long limit;
	int flags = MAP_CONTIG;

	if (size == 0)
		size = 1;
	size = round_page(size);
	/* The VM aligns physical memory to a page or to 64 KiB. */
	if (align > 64 * 1024)
		return NULL;
	if (align > PAGE_SIZE)
		flags |= MAP_ALIGNMENT_64KB;
	/*
	 * A block in one page, or a block of at most 64 KiB that starts at
	 * a multiple of 64 KiB, does not cross a boundary.
	 */
	if (boundary != 0 && size > PAGE_SIZE) {
		if (size > 64 * 1024 || boundary < 64 * 1024)
			return NULL;
		flags |= MAP_ALIGNMENT_64KB;
	}
	/* Contiguous pages below a limit that mmap(2) does not have. */
	if (fbsdkpi_host_contig_pages != NULL && high < 0xffffffffULL &&
	    high != 0xffffffULL && high != 0xfffffULL) {
		void *va;

		va = fbsdkpi_host_contig_pages(size, high,
		    (flags & MAP_ALIGNMENT_64KB) != 0);
		if (va != NULL)
			return add_pages(va, size, KP_CONTIG);
	}
	/* The lowest limit of the VM that is not above 'high'. */
	if (high >= 0xffffffffULL) {
		limit = ~0ULL;
		if (high < ~0ULL)
			flags |= MAP_LOWER4G;
	} else if (high >= 0xffffffULL) {
		limit = 0xffffffULL;
		flags |= MAP_LOWER16M;
	} else {
		limit = 0xfffffULL;
		flags |= MAP_LOWER1M;
	}
	if (limit > high && limit != ~0ULL)
		return NULL;
	return alloc_pages(size, KP_CONTIG, flags);
}

unsigned long
fbsdkpi_host_alloc_size(void *p)
{
	struct kpage *kp;
	unsigned long size;

	pthread_mutex_lock(&kmem_lock);
	kp = kpage_find((uintptr_t)p);
	size = kp == NULL ? 0 : kp->size;
	pthread_mutex_unlock(&kmem_lock);
	return size;
}

/*
 * A free of memory that the allocator did not give. The message goes to
 * the log of the driver (fbsdkpi_host_write()), with the address of the
 * caller of free, because the standard error of a service is not logged.
 */
static void __attribute__((__noreturn__))
bad_free(void *p, void *caller)
{
	char buf[96];
	int n;

	n = snprintf(buf, sizeof(buf),
	    "panic: free: %p is not kernel memory (caller %p)\n", p, caller);
	fbsdkpi_host_write(buf, (unsigned long)n);
	abort();
}

void
fbsdkpi_host_free(void *p)
{
	struct kpage *kp;
	unsigned long size;

	if (p == NULL)
		return;
	pthread_mutex_lock(&kmem_lock);
	if ((kp = kpage_find((uintptr_t)p)) == NULL) {
		pthread_mutex_unlock(&kmem_lock);
		bad_free(p, __builtin_return_address(0));
	}
	if (kp->kind >= 0) {
		void *page = free_small(kp, p);

		pthread_mutex_unlock(&kmem_lock);
		if (page != NULL)
			munmap(page, PAGE_SIZE);
		return;
	}
	if (kp->va != (uintptr_t)p) {
		pthread_mutex_unlock(&kmem_lock);
		bad_free(p, __builtin_return_address(0));
	}
	size = kp->size;
	kpage_remove(kp);
	pthread_mutex_unlock(&kmem_lock);
	munmap(p, size);
}

/*
 * A chunk of pages for a program that is not a system service (vmpage.c):
 * anonymous memory, without a memory object.
 */
void *
fbsdkpi_host_anon_chunk(unsigned long npages, int flags)
{
	int mflags = 0;

	if (flags & FBSDKPI_PAGE_CONTIG)
		mflags |= MAP_CONTIG;
	if (flags & FBSDKPI_PAGE_LOWER4G)
		mflags |= MAP_LOWER4G;
	return map_pages(npages * PAGE_SIZE, mflags);
}
