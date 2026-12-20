/*
 * The interface of the test driver vmmap_drv.c (mmap(2) of a device of the
 * FreeBSD driver shim) for vmmap_test.c.
 */
#ifndef VMMAP_TEST_H
#define VMMAP_TEST_H

#include <sys/ioccom.h>

/* The ranges of the device for mmap(2). */
#define VMT_OBJECT	0x000000	/* an OBJT_PHYS object of 2 pages */
#define VMT_PAGER	0x100000	/* a device pager: the edu registers */
#define VMT_DMMAP	0x200000	/* d_mmap(): the edu registers */
#define VMT_NPAGES	2

struct vmt_text {
	char	text[VMT_NPAGES][64];	/* the start of each page */
};

struct vmt_release {
	int	renewed;	/* pages that got a new physical page */
	int	reused;		/* pages that the driver wrote after the free */
};

struct vmt_mapfind {
	unsigned long long addr; /* the address in the process */
	int	error;		/* the result of vm_map_find() */
};

/* The driver reads the pages of the object through the direct map. */
#define VMT_READ	_IOR('V', 1, struct vmt_text)
/*
 * The driver releases the object and its pages, writes "new owner" to the
 * freed pages, and makes a new object with the text "second object".
 */
#define VMT_RELEASE	_IOR('V', 2, struct vmt_release)
/* Contiguous pages: 0 if they are correct, else a failure number. */
#define VMT_CONTIG	_IOR('V', 3, int)
/*
 * The driver maps the object into the process with vm_map_find(9), as the
 * GEM mmap ioctl of i915 does.
 */
#define VMT_MAPFIND	_IOR('V', 4, struct vmt_mapfind)

#endif
