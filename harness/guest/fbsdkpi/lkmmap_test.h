/*
 * The offsets of mmap(2) of the device of lkmmap_drv.c, for lkmmap_test.c.
 */
#ifndef LKMMAP_TEST_H
#define LKMMAP_TEST_H

#define LKM_RAM		0x000000	/* RAM pages: fault, vmf_insert_pfn */
#define LKM_BAR		0x100000	/* BAR 0: fault, fictitious pages */
#define LKM_REMAP	0x200000	/* BAR 0: io_remap_pfn_range */
#define LKM_NPAGES	2		/* the RAM pages */

#endif
