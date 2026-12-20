/*
 * The offsets of mmap(2) and the ioctl command of the device of
 * lkmmap_drv.c, for lkmmap_test.c.
 */
#ifndef LKMMAP_TEST_H
#define LKMMAP_TEST_H

#include <sys/ioccom.h>

/* LKM_ADD: the driver adds 1000 to the value (copy_from_user and
 * copy_to_user of the argument).
 */
#define LKM_ADD		_IOWR('l', 1, int)
/* LKM_SWAP: the driver swaps its two RAM pages and removes them from the
 * mappings (unmap_mapping_range()), as a GPU driver that moves a buffer.
 */
#define LKM_SWAP	_IO('l', 2)

#define LKM_RAM		0x000000	/* RAM pages: fault, vmf_insert_pfn */
#define LKM_BAR		0x100000	/* BAR 0: fault, fictitious pages */
#define LKM_REMAP	0x200000	/* BAR 0: io_remap_pfn_range */
#define LKM_NPAGES	2		/* the RAM pages */

/* RAM buffers of LKM_CACHE_NPAGES pages, each with a different cache mode
 * of the mapping (the vm_page_prot of the mmap function): write-back,
 * write-combining (pgprot_writecombine) and uncached (pgprot_noncached).
 */
#define LKM_CACHE_WB	0x300000
#define LKM_CACHE_WC	0x400000
#define LKM_CACHE_UC	0x500000
#define LKM_CACHE_NPAGES 16

/* LKM_IOTIME: the driver maps 64 KB of BAR 2 of the ivshmem device (RAM
 * of the host) with ioremap() (uncached) and ioremap_wc()
 * (write-combining), and gives the shortest time of 5 runs, in ns, to
 * write all 64-bit words of each mapping 4 times. 'error' is not 0 if a
 * mapping fails.
 */
struct lkm_iotime {
	unsigned long long	uc_write;
	unsigned long long	wc_write;
	int			error;
};
#define LKM_IOTIME	_IOR('l', 3, struct lkm_iotime)
#define LKM_IOTIME_LEN	(64 * 1024)

#endif
