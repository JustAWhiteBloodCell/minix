/*
 * The checks of mmap(2) of a device of the FreeBSD driver shim, with the
 * test driver vmmap_drv.c on /dev/fbvmmap (vmmap_test.h):
 *   - The pages of a VM object of the driver: the process reads the text
 *     that the driver wrote, and the driver reads what the process writes.
 *   - The edu registers through a device pager and through d_mmap(): the
 *     identification register and the liveness register answer.
 *   - When the driver frees the pages of the object, the pages that the
 *     process maps do not go to the driver again: the process keeps its
 *     data, the driver does not see it, and the next mmap(2) gives the new
 *     object.
 *   - vm_map_find(9) in an ioctl maps the object into the process that
 *     makes the ioctl (the GEM mmap ioctl of i915). The shim had no FreeBSD
 *     map of the process and gave no mapping: i915 then gave the address 0
 *     with success, and Xorg stopped with SIGSEGV.
 *   - Contiguous pages and the direct map of the shim.
 * The program writes a "FAIL:" line for each failure and exits with 1 if
 * a check fails.
 */
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include "vmmap_test.h"

#define DEV	"/dev/fbvmmap"
#define PAGE	4096

static int failures;

#define FAIL(...) do { printf("FAIL: " __VA_ARGS__); failures++; } while (0)

static void
check_registers(int fd, off_t off, const char *what)
{
	volatile uint32_t *reg;

	reg = mmap(NULL, PAGE, PROT_READ | PROT_WRITE, MAP_SHARED, fd, off);
	if (reg == MAP_FAILED) {
		FAIL("mmap of %s: %s\n", what, strerror(errno));
		return;
	}
	if (reg[0] != 0x010000ed)
		FAIL("%s: the edu ident register is 0x%x\n", what, reg[0]);
	reg[1] = 0x5a5a1234;
	if (reg[1] != ~0x5a5a1234U)
		FAIL("%s: the liveness register gives 0x%x\n", what, reg[1]);
	munmap((void *)reg, PAGE);
}

int
main(void)
{
	struct vmt_mapfind mf;
	struct vmt_release rel;
	struct vmt_text t;
	char *p, *q, *f = NULL;
	int fd, i, r;

	alarm(60);
	if ((fd = open(DEV, O_RDWR)) < 0) {
		printf("FAIL: open %s: %s\n", DEV, strerror(errno));
		return 1;
	}

	p = mmap(NULL, VMT_NPAGES * PAGE, PROT_READ | PROT_WRITE, MAP_SHARED,
	    fd, VMT_OBJECT);
	if (p == MAP_FAILED) {
		printf("FAIL: mmap of the object: %s\n", strerror(errno));
		return 1;
	}
	if (strcmp(p, "page of the object 0") != 0 ||
	    strcmp(p + PAGE, "page of the object 1") != 0)
		FAIL("the object has \"%.30s\" and \"%.30s\"\n", p, p + PAGE);
	strcpy(p, "written by the process 0");
	strcpy(p + PAGE, "written by the process 1");
	if (ioctl(fd, VMT_READ, &t) != 0)
		FAIL("VMT_READ: %s\n", strerror(errno));
	else if (strcmp(t.text[0], "written by the process 0") != 0 ||
	    strcmp(t.text[1], "written by the process 1") != 0)
		FAIL("the driver reads \"%s\" and \"%s\"\n", t.text[0],
		    t.text[1]);

	/* The driver maps the object with vm_map_find(). */
	if (ioctl(fd, VMT_MAPFIND, &mf) != 0)
		FAIL("VMT_MAPFIND: %s\n", strerror(errno));
	else if (mf.error != 0 || mf.addr == 0)
		FAIL("vm_map_find gives error %d and address 0x%llx\n",
		    mf.error, (unsigned long long)mf.addr);
	else {
		f = (char *)(uintptr_t)mf.addr;
		if (strcmp(f + PAGE, "written by the process 1") != 0)
			FAIL("vm_map_find: page 1 has \"%.30s\"\n", f + PAGE);
		strcpy(f, "written through vm_map_find");
		if (strcmp(p, "written through vm_map_find") != 0)
			FAIL("vm_map_find: the mmap(2) mapping has "
			    "\"%.30s\"\n", p);
		if (ioctl(fd, VMT_READ, &t) != 0)
			FAIL("VMT_READ: %s\n", strerror(errno));
		else if (strcmp(t.text[0], "written through vm_map_find") != 0)
			FAIL("vm_map_find: the driver reads \"%s\"\n",
			    t.text[0]);
		strcpy(f, "written by the process 0");
	}

	check_registers(fd, VMT_PAGER, "the device pager");
	check_registers(fd, VMT_DMMAP, "d_mmap");
	if (mmap(NULL, PAGE, PROT_READ, MAP_SHARED, fd, 0x300000) !=
	    MAP_FAILED)
		FAIL("mmap of an offset without memory works\n");

	/* The driver frees the pages that the process maps. */
	if (ioctl(fd, VMT_RELEASE, &rel) != 0)
		FAIL("VMT_RELEASE: %s\n", strerror(errno));
	else if (rel.renewed != VMT_NPAGES)
		FAIL("%d of %d freed pages got a new physical page\n",
		    rel.renewed, VMT_NPAGES);
	for (i = 0; i < VMT_NPAGES; i++) {
		char want[64];

		snprintf(want, sizeof(want), "written by the process %d", i);
		if (strcmp(p + i * PAGE, want) != 0)
			FAIL("after the free, page %d of the process has "
			    "\"%.30s\"\n", i, p + i * PAGE);
	}
	q = mmap(NULL, VMT_NPAGES * PAGE, PROT_READ, MAP_SHARED, fd,
	    VMT_OBJECT);
	if (q == MAP_FAILED)
		FAIL("mmap of the second object: %s\n", strerror(errno));
	else if (strcmp(q, "second object 0") != 0 ||
	    strcmp(q + PAGE, "second object 1") != 0)
		FAIL("the second object has \"%.30s\" and \"%.30s\"\n", q,
		    q + PAGE);

	if (ioctl(fd, VMT_CONTIG, &r) != 0)
		FAIL("VMT_CONTIG: %s\n", strerror(errno));
	else if (r != 0)
		FAIL("contiguous pages: check %d fails\n", r);

	munmap(p, VMT_NPAGES * PAGE);
	if (f != NULL)
		munmap(f, VMT_NPAGES * PAGE);
	if (q != MAP_FAILED)
		munmap(q, VMT_NPAGES * PAGE);
	close(fd);
	if (failures == 0)
		printf("ok: mmap of the pages of the shim and device memory\n");
	return failures != 0;
}
