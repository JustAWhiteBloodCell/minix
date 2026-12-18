/*
 * One physical page can have many references: one for each mapping of the
 * page, and one for the cache of VM. For example, each process maps the
 * cached pages of libc.so.
 *
 * Root cause that the checks show: the reference count of a physical page
 * of VM (struct phys_block) must hold more than 255 references. If it is 8
 * bits wide, 256 references give the count 0. Then the release of one
 * mapping frees the page, while the other mappings still map it: they see
 * the data of the next user of the page. Memory objects (VM_MEMOBJ) also
 * refused a mapping of a page that had 200 references (ENOMEM).
 *
 * The program maps one cached page of a file 300 times, releases 299 of the
 * mappings, uses memory, and checks the data of the last mapping. Then it
 * does the same with a page of a memory object (shm_open).
 */
#include <sys/mman.h>

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define PG	4096
#define NMAP	300

static int failures;

static void
check(const char *what, int ok)
{
	printf("%s: %s\n", ok ? "ok" : "FAIL", what);
	failures += !ok;
}

/* Use free pages, so that a page that VM freed by mistake gets new data. */
static void
use_memory(void)
{
	size_t len = 32 * 1024 * 1024;
	char *p = mmap(NULL, len, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE,
	    -1, 0);

	if (p != MAP_FAILED) {
		memset(p, 0x5a, len);
		munmap(p, len);
	}
}

static int
file_page(const char *path)
{
	char buf[PG], *m[NMAP];
	int fd, i, mapped = 0, good;

	memset(buf, 'F', PG);
	unlink(path);
	if ((fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0644)) < 0 ||
	    write(fd, buf, PG) != PG) {
		perror(path);
		return 1;
	}

	for (i = 0; i < NMAP; i++) {
		m[i] = mmap(NULL, PG, PROT_READ, MAP_SHARED, fd, 0);
		if (m[i] == MAP_FAILED)
			break;
		mapped++;
		(void)*(volatile char *)m[i];	/* map the cached page */
	}
	check("300 mappings of one cached file page", mapped == NMAP);

	for (i = 0; i < mapped - 1; i++)
		munmap(m[i], PG);
	use_memory();
	good = mapped > 0 && m[mapped - 1][0] == 'F' &&
	    m[mapped - 1][PG - 1] == 'F';
	check("the last mapping keeps the data of the file", good);

	close(fd);
	unlink(path);
	return 0;
}

static int
object_page(void)
{
	char *m[NMAP];
	int fd, i, mapped = 0;

	shm_unlink("/page_refs");
	if ((fd = shm_open("/page_refs", O_RDWR | O_CREAT, 0600)) < 0 ||
	    ftruncate(fd, PG) != 0) {
		check("shm_open", 0);
		return 1;
	}
	for (i = 0; i < NMAP; i++) {
		m[i] = mmap(NULL, PG, PROT_READ | PROT_WRITE, MAP_SHARED, fd,
		    0);
		if (m[i] == MAP_FAILED)
			break;
		if (i == 0)
			memset(m[0], 'S', PG);
		/* A fault maps the page of the object. */
		if (*(volatile char *)m[i] != 'S')
			break;
		mapped++;
	}
	check("300 mappings of one page of a memory object", mapped == NMAP);

	for (i = 0; i < mapped - 1; i++)
		munmap(m[i], PG);
	use_memory();
	check("the last mapping keeps the data of the object",
	    mapped > 0 && m[mapped - 1][0] == 'S' &&
	    m[mapped - 1][PG - 1] == 'S');

	close(fd);
	shm_unlink("/page_refs");
	return 0;
}

int
main(int argc, char **argv)
{
	alarm(120);
	file_page(argc > 1 ? argv[1] : "/tmp/page_refs.dat");
	object_page();
	return failures != 0;
}
