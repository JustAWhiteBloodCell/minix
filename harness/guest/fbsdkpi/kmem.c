/*
 * Check the kernel memory of the FreeBSD driver shim (libfbsdkpi):
 * malloc(9), contigmalloc(9), kmem(9), UMA zones and counter(9).
 *
 * A Linux driver gives the physical address of a kmalloc() buffer to a
 * device, thus a block of at most one page must be in one page (FreeBSD
 * and LinuxKPI expect this). The check examines the addresses of many
 * blocks of each size. free(9) must also free the memory of
 * contigmalloc(9) (LinuxKPI frees large kmalloc() blocks with free(9)).
 * The physical pages of the memory need the VUMAP privilege: edu.c
 * checks them.
 *
 * The program is FreeBSD kernel code. Compile it with the flags of FreeBSD
 * code (FBSDKPI_CC in harness/mxh/suites.py) and link it with -lfbsdkpi
 * -lpthread.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/counter.h>
#include <sys/kernel.h>
#include <sys/kthread.h>
#include <sys/lock.h>
#include <sys/malloc.h>
#include <sys/mutex.h>
#include <sys/proc.h>

#include <machine/bus.h>

#include <vm/vm.h>
#include <vm/vm_extern.h>
#include <vm/uma.h>

#include <fbsdkpi.h>

static MALLOC_DEFINE(M_KMEMTEST, "kmemtest", "kmem test");

static int failures;

#define CHECK(cond, ...) do {						\
	if (!(cond)) {							\
		printf("FAIL: " __VA_ARGS__);				\
		printf("\n");						\
		failures++;						\
	}								\
} while (0)

#define NBLOCKS		64

static void
check_malloc(void)
{
	static const size_t sizes[] = { 1, 24, 100, 700, 1500, 2100, 3000,
	    4000, PAGE_SIZE };
	void *p[NBLOCKS];
	size_t size;
	u_int i, j, crossing, unaligned;
	char *q;

	for (i = 0; i < nitems(sizes); i++) {
		size = sizes[i];
		crossing = unaligned = 0;
		for (j = 0; j < NBLOCKS; j++) {
			p[j] = malloc(size, M_KMEMTEST, M_WAITOK);
			if (trunc_page((uintptr_t)p[j]) !=
			    trunc_page((uintptr_t)p[j] + size - 1))
				crossing++;
			if ((uintptr_t)p[j] % MIN(size, 16) != 0)
				unaligned++;
			memset(p[j], 0xa5, size);
		}
		CHECK(crossing == 0,
		    "malloc: %u of %d blocks of %zu bytes cross a page "
		    "boundary", crossing, NBLOCKS, size);
		CHECK(unaligned == 0, "malloc: %u blocks of %zu bytes are not "
		    "aligned", unaligned, size);
		CHECK(malloc_usable_size(p[0]) >= size,
		    "malloc_usable_size gives %zu for %zu bytes",
		    malloc_usable_size(p[0]), size);
		for (j = 0; j < NBLOCKS; j++)
			free(p[j], M_KMEMTEST);
	}

	/* M_ZERO gives zeroes in a block that was used before. */
	q = malloc(3000, M_KMEMTEST, M_WAITOK | M_ZERO);
	for (i = 0; i < 3000 && q[i] == 0; i++)
		;
	CHECK(i == 3000, "malloc M_ZERO: byte %u is not zero", i);
	free(q, M_KMEMTEST);

	/* Large blocks and realloc. */
	q = malloc(3 * PAGE_SIZE + 5, M_KMEMTEST, M_WAITOK);
	CHECK(((uintptr_t)q & PAGE_MASK) == 0, "a large block is not at a "
	    "page boundary");
	memset(q, 7, 3 * PAGE_SIZE + 5);
	q = realloc(q, 10 * PAGE_SIZE, M_KMEMTEST, M_WAITOK);
	CHECK(q[3 * PAGE_SIZE + 4] == 7, "realloc lost the data");
	q = realloc(q, 100, M_KMEMTEST, M_WAITOK);
	CHECK(q[99] == 7, "realloc to a small block lost the data");
	CHECK(malloc_usable_size(q) < PAGE_SIZE,
	    "realloc to 100 bytes kept %zu bytes", malloc_usable_size(q));
	free(q, M_KMEMTEST);
	free(NULL, M_KMEMTEST);
}

static void
check_contig(void)
{
	void *p;

	p = contigmalloc(5 * PAGE_SIZE, M_KMEMTEST, M_NOWAIT, 0,
	    BUS_SPACE_MAXADDR_32BIT, PAGE_SIZE, 0);
	CHECK(p != NULL, "contigmalloc of 5 pages fails");
	if (p != NULL) {
		CHECK(((uintptr_t)p & PAGE_MASK) == 0,
		    "contigmalloc: %p is not at a page boundary", p);
		memset(p, 1, 5 * PAGE_SIZE);
		CHECK(malloc_usable_size(p) >= 5 * PAGE_SIZE,
		    "contigmalloc: the usable size is %zu",
		    malloc_usable_size(p));
		/* free(9) frees the memory of contigmalloc(9). */
		free(p, M_KMEMTEST);
	}
	p = kmem_alloc_contig(PAGE_SIZE * 2, M_WAITOK | M_ZERO, 0,
	    ~(vm_paddr_t)0, 64 * 1024, 0, VM_MEMATTR_DEFAULT);
	CHECK(p != NULL && *(char *)p == 0, "kmem_alloc_contig fails");
	kmem_free(p, PAGE_SIZE * 2);

	/* The VM does not align physical memory to more than 64 KiB. */
	p = contigmalloc(PAGE_SIZE, M_KMEMTEST, M_NOWAIT, 0, ~(vm_paddr_t)0,
	    1024 * 1024, 0);
	CHECK(p == NULL, "contigmalloc with an alignment of 1 MiB works");
}

/* UMA: the zone functions and the alignment of the items. */
struct item {
	int	magic;
	int	ctor_done;
	char	data[200];
};

static int n_init, n_fini, n_ctor, n_dtor;

static int
item_init(void *mem, int size, int flags)
{

	n_init++;
	((struct item *)mem)->magic = 0x1234;
	return (0);
}

static void
item_fini(void *mem, int size)
{

	n_fini++;
}

static int
item_ctor(void *mem, int size, void *arg, int flags)
{
	struct item *it = mem;

	n_ctor++;
	if (it->magic != 0x1234)
		return (EINVAL);
	it->ctor_done = (int)(intptr_t)arg;
	return (0);
}

static void
item_dtor(void *mem, int size, void *arg)
{

	n_dtor++;
}

static void
check_uma(void)
{
	struct item *it[8];
	uma_zone_t zone;
	uint64_t *z;
	int i;

	zone = uma_zcreate("test items", sizeof(struct item), item_ctor,
	    item_dtor, item_init, item_fini, 255, 0);
	for (i = 0; i < 8; i++) {
		it[i] = uma_zalloc_arg(zone, (void *)(intptr_t)(i + 1),
		    M_WAITOK);
		CHECK(it[i]->magic == 0x1234 && it[i]->ctor_done == i + 1,
		    "uma: item %d is not constructed", i);
		CHECK(((uintptr_t)it[i] & 255) == 0,
		    "uma: item %p is not aligned to 256 bytes", it[i]);
	}
	CHECK(uma_zone_get_cur(zone) == 8, "uma: %d items, not 8",
	    uma_zone_get_cur(zone));
	uma_zone_set_max(zone, 8);
	CHECK(uma_zalloc(zone, M_NOWAIT) == NULL,
	    "uma: an item above the limit");
	for (i = 0; i < 8; i++)
		uma_zfree(zone, it[i]);
	CHECK(n_init == 8 && n_ctor == 8 && n_dtor == 8 && n_fini == 8,
	    "uma: init %d ctor %d dtor %d fini %d, not 8", n_init, n_ctor,
	    n_dtor, n_fini);
	CHECK(uma_zone_get_cur(zone) == 0, "uma: %d items after the frees",
	    uma_zone_get_cur(zone));
	uma_zdestroy(zone);

	/* UMA_ZONE_ZINIT and M_ZERO. */
	zone = uma_zcreate("zeroed", 3000, NULL, NULL, NULL, NULL,
	    UMA_ALIGN_PTR, UMA_ZONE_ZINIT);
	z = uma_zalloc(zone, M_WAITOK);
	memset(z, 0xff, 3000);
	uma_zfree(zone, z);
	z = uma_zalloc(zone, M_WAITOK);
	CHECK(z[0] == 0 && z[374] == 0, "uma: a ZINIT item is not zero");
	uma_zfree(zone, z);
	uma_zdestroy(zone);
}

/* counter(9): threads add to one counter. */
#define NTHREADS	4
#define NADDS		100000

static counter_u64_t test_counter;
static struct mtx done_mtx;
static int done;

static void
counter_thread(void *arg)
{
	int i;

	for (i = 0; i < NADDS; i++)
		counter_u64_add(test_counter, 1);
	mtx_lock(&done_mtx);
	done++;
	wakeup(&done);
	mtx_unlock(&done_mtx);
	kthread_exit();
}

static void
check_counter(void)
{
	int i;

	test_counter = counter_u64_alloc(M_WAITOK);
	mtx_init(&done_mtx, "done", NULL, MTX_DEF);
	for (i = 0; i < NTHREADS; i++)
		kthread_add(counter_thread, NULL, NULL, NULL, 0, 0, "cnt%d",
		    i);
	mtx_lock(&done_mtx);
	while (done < NTHREADS)
		if (msleep(&done, &done_mtx, 0, "done", 30 * hz) != 0)
			break;
	mtx_unlock(&done_mtx);
	CHECK(counter_u64_fetch(test_counter) == NTHREADS * NADDS,
	    "counter: %ju, not %d", (uintmax_t)counter_u64_fetch(test_counter),
	    NTHREADS * NADDS);
	counter_u64_zero(test_counter);
	CHECK(counter_u64_fetch(test_counter) == 0, "counter_u64_zero");
	counter_u64_free(test_counter);
}

int main(void);

int
main(void)
{

	fbsdkpi_init();
	check_malloc();
	check_contig();
	check_uma();
	check_counter();
	printf("%s: %d failures\n", failures ? "FAIL" : "ok", failures);
	return (failures != 0);
}
