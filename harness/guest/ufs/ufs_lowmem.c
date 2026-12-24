/*
 * Checks that the UFS service lives when user processes use all memory: a
 * child takes all the memory that VM gives to user processes, and then the
 * program writes, syncs and reads a file of 64 MB on UFS.
 *
 * Root cause: the buffer cache of libfbsdvfs grew without a check of the free
 * memory, and its pages came on demand. VM keeps a reserve of up to 16 MB for
 * the page faults of system processes; the cache grew into the reserve, and
 * a page fault of the UFS service then failed: the service died. VFS was
 * then without the file system (posix test64 writes a core file at this
 * point).
 *
 * Usage: ufs_lowmem DIR
 */
#include <sys/mman.h>
#include <sys/wait.h>
#include <err.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define CHUNK	(64 * 1024)
#define TOTAL	(64L * 1024 * 1024)
#define HOG	(1024 * 1024)
#define HEADROOM 4			/* MB that the child gives back */

static char buf[CHUNK], back[CHUNK];

/*
 * Take memory until VM refuses it, then give back HEADROOM, so that the page
 * faults of user processes (the shell, this program) do not fail. The free
 * memory stays below the limit of the buffer cache. Tell the parent, and wait
 * until it ends.
 */
static void
hog(int fd)
{
	long mb = 0;
	char *p, *last[HEADROOM];
	int i;

	for (;;) {
		p = mmap(NULL, HOG, PROT_READ | PROT_WRITE,
		    MAP_ANON | MAP_PRIVATE | MAP_PREALLOC, -1, 0);
		if (p == MAP_FAILED)
			break;
		last[mb++ % HEADROOM] = p;
	}
	for (i = 0; i < HEADROOM && i < mb; i++)
		(void)munmap(last[i], HOG);
	mb -= i;
	(void)write(fd, &mb, sizeof(mb));
	for (i = 0; i < 600 && getppid() != 1; i++)
		sleep(1);
	_exit(0);
}

int
main(int argc, char **argv)
{
	char path[256];
	long mb, off;
	int p[2], fd, failures = 0, i;
	ssize_t r;
	pid_t pid;

	if (argc != 2)
		errx(2, "usage: ufs_lowmem DIR");
	alarm(600);
	snprintf(path, sizeof(path), "%s/big", argv[1]);
	/* The pages of the buffers are present before the memory is gone. */
	memset(buf, 1, sizeof(buf));
	memset(back, 1, sizeof(back));
	if (pipe(p) != 0)
		err(1, "pipe");
	if ((pid = fork()) == 0) {
		close(p[0]);
		hog(p[1]);
	}
	close(p[1]);
	if (read(p[0], &mb, sizeof(mb)) != sizeof(mb))
		errx(1, "the memory child did not answer");
	printf("the child took %ld MB\n", mb);

	if ((fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0644)) < 0) {
		printf("FAIL: open %s: %s\n", path, strerror(errno));
		failures++;
		goto out;
	}
	for (off = 0; off < TOTAL; off += CHUNK) {
		for (i = 0; i < CHUNK; i += 4096)
			buf[i] = (char)(off / CHUNK + i / 4096);
		if ((r = write(fd, buf, CHUNK)) != CHUNK) {
			printf("FAIL: write at %ld: %zd, %s\n", off, r,
			    strerror(errno));
			failures++;
			goto out;
		}
	}
	if (fsync(fd) != 0) {
		printf("FAIL: fsync: %s\n", strerror(errno));
		failures++;
	}
	if (lseek(fd, 0, SEEK_SET) != 0)
		err(1, "lseek");
	for (off = 0; off < TOTAL; off += CHUNK) {
		for (i = 0; i < CHUNK; i += 4096)
			buf[i] = (char)(off / CHUNK + i / 4096);
		if (read(fd, back, CHUNK) != CHUNK ||
		    memcmp(buf, back, CHUNK) != 0) {
			printf("FAIL: the data at %ld is not correct\n", off);
			failures++;
			break;
		}
	}
	close(fd);
out:
	kill(pid, SIGKILL);
	waitpid(pid, NULL, 0);
	if (unlink(path) != 0) {
		printf("FAIL: unlink after the check: %s\n", strerror(errno));
		failures++;
	}
	if (failures == 0)
		printf("PASS: UFS with all user memory in use\n");
	return failures != 0;
}
