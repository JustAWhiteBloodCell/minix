/*
 * Check that memory below 16 MB stays free after the boot. ISA DMA can only
 * use this memory: the floppy driver needs 128 KB of contiguous memory below
 * 16 MB (alloc_contig() with AC_LOWER16M).
 *
 * Root cause: VM took pages for all requests from high to low memory, with a
 * position that it kept from one request to the next. In the boot, the
 * position came below 16 MB, and the pages of the services took that memory.
 * With the larger boot RAM disk of ZFS, the floppy driver stopped at each boot
 * with "couldn't allocate dma buffer".
 *
 * The program takes contiguous blocks of 128 KB below 16 MB (MAP_LOWER16M),
 * as many as it can. At least 1 MB must be free.
 */
#include <sys/mman.h>

#include <stdio.h>

#define BLOCK	(128 * 1024)
#define NEEDED	8		/* 1 MB */

int
main(void)
{
	void *p;
	int n;

	for (n = 0; n < NEEDED; n++) {
		p = mmap(NULL, BLOCK, PROT_READ | PROT_WRITE,
		    MAP_ANON | MAP_PREALLOC | MAP_CONTIG | MAP_LOWER16M, -1, 0);
		if (p == MAP_FAILED)
			break;
	}
	if (n < NEEDED) {
		printf("FAIL: only %d blocks of 128 KB are free below 16 MB, "
		    "%d are necessary\n", n, NEEDED);
		return 1;
	}
	printf("PASS: %d blocks of 128 KB are free below 16 MB\n", n);
	return 0;
}
