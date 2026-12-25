/*
 * memeat MB: take MB megabytes of anonymous memory and write each page, as a
 * program that needs memory fast. Exit 0 when all pages are written. A page
 * fault that VM cannot handle ends the program with SIGSEGV.
 *
 * lowmem.sh uses it: the pages must come from the cache of the zfs service.
 */
#include <sys/mman.h>

#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#define CHUNK	(1024 * 1024)

int
main(int argc, char *argv[])
{
	long mb, i, off, page = sysconf(_SC_PAGESIZE);
	char *p;

	if (argc != 2 || (mb = atol(argv[1])) <= 0) {
		fprintf(stderr, "usage: memeat MB\n");
		return 2;
	}
	alarm(120);
	for (i = 0; i < mb; i++) {
		p = mmap(NULL, CHUNK, PROT_READ | PROT_WRITE,
		    MAP_PRIVATE | MAP_ANON, -1, 0);
		if (p == MAP_FAILED) {
			printf("memeat: mmap failed after %ld MB\n", i);
			return 1;
		}
		for (off = 0; off < CHUNK; off += page)
			p[off] = 1;
	}
	printf("memeat: %ld MB written\n", mb);
	return 0;
}
