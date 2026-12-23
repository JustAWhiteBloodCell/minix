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
 *     physically contiguous.
 *   - A larger block has its own pages (KP_LARGE). They are not
 *     physically contiguous, as in FreeBSD.
 *   - Contiguous memory (KP_CONTIG) comes from mmap() with MAP_CONTIG.
 * A table of pages gives the kind of each page, thus free() and the size
 * functions work for all kinds of blocks. The pages of the size classes
 * stay in their class.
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
#define NBUCKETS	1024

enum { KP_LARGE = -1, KP_CONTIG = -2 };

/* A page of a size class, or the first page of a large block. */
struct kpage {
	struct kpage	*next;
	uintptr_t	 va;
	unsigned long	 size;		/* KP_LARGE, KP_CONTIG: the length */
	int		 kind;		/* the size class, or KP_* */
};

void *(*fbsdkpi_host_contig_pages)(unsigned long size,
    unsigned long long high, int align64k);

static pthread_mutex_t kmem_lock = PTHREAD_MUTEX_INITIALIZER;
static struct kpage *kpages[NBUCKETS];
static void *freelist[NCLASSES];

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

static int
kpage_add(uintptr_t va, unsigned long size, int kind)
{
	struct kpage *kp;

	if ((kp = malloc(sizeof(*kp))) == NULL)
		return -1;
	kp->va = va;
	kp->size = size;
	kp->kind = kind;
	kp->next = kpages[bucket(va)];
	kpages[bucket(va)] = kp;
	return 0;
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

/* Give the size class pages of new memory. */
static int
class_refill(int cls)
{
	unsigned long csize = MINSIZE << cls, off;
	uintptr_t va;
	int i;

	if ((va = (uintptr_t)map_pages(CHUNK_PAGES * PAGE_SIZE, 0)) == 0)
		return -1;
	for (i = 0; i < CHUNK_PAGES; i++) {
		if (kpage_add(va + i * PAGE_SIZE, csize, cls) != 0) {
			munmap((void *)(va + i * PAGE_SIZE),
			    (CHUNK_PAGES - i) * PAGE_SIZE);
			break;
		}
	}
	for (off = (unsigned long)i * PAGE_SIZE; off > 0; off -= csize) {
		*(void **)(va + off - csize) = freelist[cls];
		freelist[cls] = (void *)(va + off - csize);
	}
	return i > 0 ? 0 : -1;
}

static void *
alloc_small(unsigned long size)
{
	void *p;
	int cls = 0;

	while ((MINSIZE << cls) < size)
		cls++;
	pthread_mutex_lock(&kmem_lock);
	if (freelist[cls] == NULL && class_refill(cls) != 0) {
		pthread_mutex_unlock(&kmem_lock);
		return NULL;
	}
	p = freelist[cls];
	freelist[cls] = *(void **)p;
	pthread_mutex_unlock(&kmem_lock);
	return p;
}

/* Record pages at 'va' as a block of kind 'kind'. */
static void *
add_pages(void *va, unsigned long size, int kind)
{
	int r;

	pthread_mutex_lock(&kmem_lock);
	r = kpage_add((uintptr_t)va, size, kind);
	pthread_mutex_unlock(&kmem_lock);
	if (r != 0) {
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
		*(void **)p = freelist[kp->kind];
		freelist[kp->kind] = p;
		pthread_mutex_unlock(&kmem_lock);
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
