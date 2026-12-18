/*
 * Writable MAP_SHARED mappings of disk files.
 *
 * The pages of a file mapping are the pages of the block cache of the file
 * system. A write through a shared mapping must thus change the file: read(2)
 * of the file and the other mappings of it see the change at once, and the
 * file system writes the change to the disk after msync(2), munmap(2) or the
 * exit of the process.
 *
 * Root cause that the checks show: a writable shared mapping needs a path
 * that tells the file system which cached blocks a process changed, and a
 * disk block for each page in a hole of the file. Without it, VM must refuse
 * the mapping (ENXIO). The path is the poke request of the file system
 * (REQ_POKE): it gives each page a disk block and marks the block dirty. VM
 * sends it on the first write to a page, and again for the written pages at
 * msync, munmap and exit.
 *
 * Usage:
 *   mmap_shared DIR           coherence checks with files in DIR
 *   mmap_shared write FILE    write through a mapping of FILE, then exit
 *   mmap_shared verify FILE   check that FILE has the data of "write"
 * mmap_shared.sh runs "write" and "verify" with an unmount between them,
 * so that "verify" reads the disk and not the cache.
 */
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define PG	4096
#define NPG	4	/* pages in the "write" file; page 2 is a hole */

static int failures;

static void
check(const char *what, int ok)
{
	if (!ok) {
		printf("FAIL: %s\n", what);
		failures++;
	} else
		printf("ok: %s\n", what);
}

static char
pattern(int page, int i)
{
	return (char)('A' + (page * 7 + i) % 26);
}

/* Make a file of 'npg' pages. Page 'hole' is a hole (no disk block). */
static int
make_file(const char *path, int npg, int hole)
{
	char buf[PG];
	int fd, p;

	unlink(path);
	if ((fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0644)) < 0)
		return -1;
	for (p = 0; p < npg; p++) {
		if (p == hole)
			continue;
		memset(buf, '0' + p, PG);
		if (pwrite(fd, buf, PG, (off_t)p * PG) != PG)
			return -1;
	}
	if (ftruncate(fd, (off_t)npg * PG) != 0)
		return -1;
	return fd;
}

static int
do_write(const char *path)
{
	char *m;
	int fd, p, i;

	if ((fd = make_file(path, NPG, 2)) < 0) {
		perror(path);
		return 1;
	}
	m = mmap(NULL, NPG * PG, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	if (m == MAP_FAILED) {
		printf("FAIL: mmap MAP_SHARED PROT_WRITE: %s\n",
		    strerror(errno));
		return 1;
	}
	close(fd);
	/* Pages 0 and 1: msync. Pages 2 (the hole) and 3: only the exit. */
	for (p = 0; p < NPG; p++)
		for (i = 0; i < PG; i += 512)
			m[p * PG + i] = pattern(p, i);
	if (msync(m, 2 * PG, MS_SYNC) != 0) {
		printf("FAIL: msync: %s\n", strerror(errno));
		return 1;
	}
	return 0;	/* no munmap: the exit must write pages 2 and 3 */
}

static int
do_verify(const char *path)
{
	char buf[PG];
	int fd, p, i, bad;
	struct stat st;

	if ((fd = open(path, O_RDONLY)) < 0) {
		perror(path);
		return 1;
	}
	fstat(fd, &st);
	check("the file size does not change", st.st_size == NPG * PG);
	for (p = 0; p < NPG; p++) {
		char what[80];

		pread(fd, buf, PG, (off_t)p * PG);
		bad = 0;
		for (i = 0; i < PG; i++) {
			char want = (i % 512 == 0) ? pattern(p, i) :
			    (p == 2 ? 0 : '0' + p);
			bad += buf[i] != want;
		}
		snprintf(what, sizeof(what), "page %d%s is on the disk", p,
		    p < 2 ? " (msync)" : p == 2 ? " (hole, exit)" : " (exit)");
		check(what, bad == 0);
	}
	return failures != 0;
}

static int
do_checks(const char *dir)
{
	char path[256], buf[16];
	char *m, *m2;
	int fd, rfd, status;
	struct stat st1, st2;
	pid_t pid;

	snprintf(path, sizeof(path), "%s/mmap_shared.%d", dir, (int)getpid());
	if ((fd = make_file(path, 3, 1)) < 0) {
		perror(path);
		return 1;
	}

	m = mmap(NULL, 3 * PG, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	check("mmap MAP_SHARED PROT_WRITE of a disk file", m != MAP_FAILED);
	if (m == MAP_FAILED) {
		printf("  errno %d (%s)\n", errno, strerror(errno));
		unlink(path);
		return 1;
	}

	/* A write through the mapping is in the file at once. */
	memcpy(m + 10, "hello", 5);
	memset(buf, 0, sizeof(buf));
	pread(fd, buf, 5, 10);
	check("read(2) sees a write through the mapping",
	    memcmp(buf, "hello", 5) == 0);

	/* A write in a hole of the file. */
	memcpy(m + PG + 20, "hole", 4);
	pread(fd, buf, 4, PG + 20);
	check("read(2) sees a write in a hole", memcmp(buf, "hole", 4) == 0);
	check("the rest of the hole page reads as zero", m[PG] == 0 &&
	    m[2 * PG - 1] == 0);

	/* write(2) changes the mapping. */
	pwrite(fd, "WRITE", 5, 2 * PG + 100);
	check("the mapping sees write(2)", memcmp(m + 2 * PG + 100, "WRITE",
	    5) == 0);

	/* A second mapping of the file shares the pages. */
	m2 = mmap(NULL, 3 * PG, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	check("a second shared mapping", m2 != MAP_FAILED);
	if (m2 != MAP_FAILED) {
		m2[30] = 'Z';
		check("the first mapping sees a write to the second",
		    m[30] == 'Z');
		munmap(m2, 3 * PG);
	}

	/* A child process writes through the inherited mapping. */
	if ((pid = fork()) == 0) {
		alarm(10);
		memcpy(m + 2 * PG + 200, "child", 5);
		_exit(0);
	}
	waitpid(pid, &status, 0);
	check("the parent sees a write of the child",
	    memcmp(m + 2 * PG + 200, "child", 5) == 0);

	/* msync marks the file as changed. */
	fstat(fd, &st1);
	sleep(1);
	m[40] = 'M';
	check("msync MS_SYNC", msync(m, 3 * PG, MS_SYNC) == 0);
	fstat(fd, &st2);
	check("msync updates the modification time",
	    st2.st_mtime > st1.st_mtime);
	check("msync MS_ASYNC", msync(m, PG, MS_ASYNC) == 0);
	check("msync MS_INVALIDATE", msync(m, PG, MS_INVALIDATE) == 0);
	check("msync of an address that is not mapped gives ENOMEM",
	    msync((char *)PG, PG, MS_SYNC) == -1 && errno == ENOMEM);
	munmap(m, 3 * PG);

	/* A read-only mapping of a writable descriptor: mprotect(2). */
	m = mmap(NULL, PG, PROT_READ, MAP_SHARED, fd, 0);
	check("mprotect PROT_WRITE of a shared file mapping",
	    m != MAP_FAILED && mprotect(m, PG, PROT_READ | PROT_WRITE) == 0);
	if (m != MAP_FAILED) {
		m[50] = 'P';
		pread(fd, buf, 1, 50);
		check("read(2) sees a write after mprotect", buf[0] == 'P');
		munmap(m, PG);
	}

	/* A descriptor that is open for reading only. */
	rfd = open(path, O_RDONLY);
	m = mmap(NULL, PG, PROT_READ | PROT_WRITE, MAP_SHARED, rfd, 0);
	check("PROT_WRITE of a read-only descriptor gives EACCES",
	    m == MAP_FAILED && errno == EACCES);
	m = mmap(NULL, PG, PROT_READ, MAP_SHARED, rfd, 0);
	check("mprotect PROT_WRITE of a read-only descriptor gives EACCES",
	    m != MAP_FAILED && mprotect(m, PG, PROT_READ | PROT_WRITE) == -1 &&
	    errno == EACCES);
	close(rfd);

	close(fd);
	unlink(path);
	return failures != 0;
}

int
main(int argc, char **argv)
{

	alarm(60);
	if (argc == 3 && strcmp(argv[1], "write") == 0)
		return do_write(argv[2]);
	if (argc == 3 && strcmp(argv[1], "verify") == 0)
		return do_verify(argv[2]);
	if (argc == 2)
		return do_checks(argv[1]);
	fprintf(stderr, "usage: mmap_shared DIR | write FILE | verify FILE\n");
	return 2;
}
