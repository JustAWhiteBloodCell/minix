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
 */
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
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

	check(mmap(NULL, PAGE, PROT_READ, MAP_SHARED, fd, 0x300000) ==
	    MAP_FAILED, "mmap at an offset that the driver refuses fails");

	v = 5;
	check(ioctl(fd, LKM_ADD, &v) == 0 && v == 1005,
	    "an ioctl of the Linux driver copies its argument in and out");

	close(fd);
	if (failures == 0)
		printf("ok: mmap of a Linux driver\n");
	return failures != 0;
}
