/*
 * mmap(2) of the device of a Linux driver on LinuxKPI (lkmmap_drv.c):
 *
 * 1. The RAM pages of the driver through its fault handler
 *    (vmf_insert_pfn()): the process sees the text of the driver, and the
 *    driver sees the writes of the process (read(2)).
 * 2. BAR 0 of the edu device through the fault handler (fictitious pages
 *    of a registered range): the identification register gives 0xed, and
 *    the liveness register gives the inverse of the value written.
 * 3. BAR 0 through io_remap_pfn_range() (the scatter/gather pager).
 * 4. A second mapping of the RAM pages uses the same VM object.
 * 5. The driver swaps its RAM pages and calls unmap_mapping_range(): the
 *    next access of the process gets the new pages from the fault handler.
 *    LinuxKPI removes the pages with cdev_mgtdev_pager_free_pages() and
 *    pmap_remove_all(); the shim revokes them in VM, and is the pager of
 *    the memory object.
 * 6. The cache modes of mappings: the driver maps three RAM buffers with
 *    write-back, write-combining and uncached memory (vm_page_prot). The
 *    test measures the time of reads and writes: reads of write-combining
 *    and uncached memory are much slower than reads of write-back memory,
 *    and writes of uncached memory are much slower than writes of
 *    write-combining memory. The kernel sets the page attribute table
 *    (PAT) of each CPU, VM puts the cache mode of the memory object into
 *    the page table entries, and the shim gives VM the memory attribute of
 *    the VM object. If one part is missing, all buffers are write-back.
 *    With KVM on an AMD host (nested paging), the cache mode of the guest
 *    applies.
 * 7. ioremap() and ioremap_wc() of the driver (pmap_mapdev_attr() of the
 *    shim, vm_map_phys_cache()): writes to the BAR of the ivshmem device
 *    (RAM of the host) through the uncached mapping are much slower than
 *    through the write-combining mapping.
 */
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "lkmmap_test.h"

#define PAGE		4096
#define EDU_IDENT	0x00
#define EDU_LIVENESS	0x04

static int failures;

static void
check(int ok, const char *title)
{
	if (!ok) {
		printf("FAIL: %s\n", title);
		failures++;
	}
}

static void
check_bar(volatile uint32_t *bar, const char *what)
{
	char title[128];

	snprintf(title, sizeof(title), "%s: the identification register",
	    what);
	check((bar[EDU_IDENT / 4] & 0xff) == 0xed, title);
	bar[EDU_LIVENESS / 4] = 0x12345678;
	snprintf(title, sizeof(title), "%s: the liveness register", what);
	check(bar[EDU_LIVENESS / 4] == ~0x12345678U, title);
}

static uint64_t
now_ns(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000000000 + ts.tv_nsec;
}

/*
 * The shortest time of 5 runs, in ns: each run reads or writes all 64-bit
 * words of the buffer 4 times.
 */
static uint64_t
buffer_time(volatile uint64_t *p, size_t len, int write)
{
	uint64_t best = UINT64_MAX, t, sum = 0;
	size_t i, n = len / sizeof(*p);
	int run, k;

	for (run = 0; run < 5; run++) {
		t = now_ns();
		for (k = 0; k < 4; k++)
			for (i = 0; i < n; i++) {
				if (write)
					p[i] = i + k;
				else
					sum += p[i];
			}
		t = now_ns() - t;
		if (t < best)
			best = t;
	}
	(void)sum;
	return best;
}

static void
check_cache_modes(int fd)
{
	static const struct {
		off_t offset;
		const char *name;
	} modes[3] = {
		{ LKM_CACHE_WB, "write-back" },
		{ LKM_CACHE_WC, "write-combining" },
		{ LKM_CACHE_UC, "uncached" },
	};
	size_t len = LKM_CACHE_NPAGES * PAGE;
	uint64_t rd[3], wr[3];
	void *p;
	int i;

	for (i = 0; i < 3; i++) {
		p = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_SHARED, fd,
		    modes[i].offset);
		if (p == MAP_FAILED) {
			printf("FAIL: mmap of the %s buffer\n", modes[i].name);
			failures++;
			return;
		}
		/* The first access maps the pages (fault handler). */
		memset(p, 1, len);
		rd[i] = buffer_time(p, len, 0);
		wr[i] = buffer_time(p, len, 1);
		munmap(p, len);
		printf("%s: read %llu us, write %llu us\n", modes[i].name,
		    (unsigned long long)rd[i] / 1000,
		    (unsigned long long)wr[i] / 1000);
	}
	/* Each limit is far from the values of a correct system: uncached
	 * reads take approximately 50 times longer, and uncached writes
	 * approximately 10 times longer than write-combining writes.
	 */
	check(rd[1] > 4 * rd[0],
	    "reads of the write-combining buffer are slow (not write-back)");
	check(rd[2] > 4 * rd[0],
	    "reads of the uncached buffer are slow (not write-back)");
	check(wr[2] > 3 * wr[1],
	    "writes of the write-combining buffer are faster than writes of "
	    "the uncached buffer");
}

static void
check_iotime(int fd)
{
	struct lkm_iotime t;

	if (ioctl(fd, LKM_IOTIME, &t) != 0) {
		printf("FAIL: LKM_IOTIME: %s\n", strerror(errno));
		failures++;
		return;
	}
	if (t.error != 0) {
		printf("FAIL: ioremap of the ivshmem BAR: error %d\n", t.error);
		failures++;
		return;
	}
	printf("ioremap: write %llu us; ioremap_wc: write %llu us\n",
	    t.uc_write / 1000, t.wc_write / 1000);
	check(t.uc_write > 3 * t.wc_write,
	    "writes through ioremap_wc() are faster than through ioremap()");
}

int
main(void)
{
	char buf[64], *p, *q;
	void *b;
	int fd, v;

	alarm(60);
	if ((fd = open("/dev/lkmmap", O_RDWR)) < 0) {
		printf("FAIL: open /dev/lkmmap\n");
		return 1;
	}

	p = mmap(NULL, LKM_NPAGES * PAGE, PROT_READ | PROT_WRITE, MAP_SHARED,
	    fd, LKM_RAM);
	check(p != MAP_FAILED, "mmap of the RAM pages");
	if (p != MAP_FAILED) {
		check(!strcmp(p, "lkpi page 0") &&
		    !strcmp(p + PAGE, "lkpi page 1"),
		    "the RAM pages have the text of the driver");
		strcpy(p, "written by the process");
		memset(buf, 0, sizeof(buf));
		check(read(fd, buf, sizeof(buf)) > 0 &&
		    !strcmp(buf, "written by the process"),
		    "the driver sees the write of the process");
		q = mmap(NULL, PAGE, PROT_READ, MAP_SHARED, fd, LKM_RAM);
		check(q != MAP_FAILED && !strcmp(q, "written by the process"),
		    "a second mapping has the same page");
		if (q != MAP_FAILED)
			munmap(q, PAGE);
		check(ioctl(fd, LKM_SWAP) == 0,
		    "the driver swaps its pages (unmap_mapping_range)");
		check(!strcmp(p, "lkpi page 1") &&
		    !strcmp(p + PAGE, "written by the process"),
		    "after unmap_mapping_range the mapping has the new pages");
		munmap(p, LKM_NPAGES * PAGE);
	}

	b = mmap(NULL, PAGE, PROT_READ | PROT_WRITE, MAP_SHARED, fd, LKM_BAR);
	check(b != MAP_FAILED, "mmap of the BAR through the fault handler");
	if (b != MAP_FAILED) {
		check_bar(b, "fault handler");
		munmap(b, PAGE);
	}

	b = mmap(NULL, PAGE, PROT_READ | PROT_WRITE, MAP_SHARED, fd,
	    LKM_REMAP);
	check(b != MAP_FAILED, "mmap of the BAR with io_remap_pfn_range");
	if (b != MAP_FAILED) {
		check_bar(b, "io_remap_pfn_range");
		munmap(b, PAGE);
	}

	check_cache_modes(fd);
	check_iotime(fd);

	check(mmap(NULL, PAGE, PROT_READ, MAP_SHARED, fd, 0x600000) ==
	    MAP_FAILED, "mmap at an offset that the driver refuses fails");

	v = 5;
	check(ioctl(fd, LKM_ADD, &v) == 0 && v == 1005,
	    "an ioctl of the Linux driver copies its argument in and out");

	close(fd);
	if (failures == 0)
		printf("ok: mmap of a Linux driver\n");
	return failures != 0;
}
