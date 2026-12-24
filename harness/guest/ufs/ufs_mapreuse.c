/*
 * The pages of a shared mapping of a file that is gone must not go to a new
 * file with the same number.
 *
 * The UFS file server keeps a table of the pages that VM maps (mapcache.c).
 * A write to a page of a shared mapping marks the page "poked", and a sync
 * writes the poked pages that changed to the file. The server removed the
 * pages of a number only when a new regular file got the number. When a
 * directory, a device node or a symbolic link got the number of a file that
 * had poked pages, the next sync wrote the pages to it: a directory made the
 * server panic ("ffs_write: dir write"), and a symbolic link got the data of
 * the old file. minix-install showed this when pkg removed its SQLite files
 * and the installer then made directories.
 *
 * The program writes to a shared mapping of a file, removes the file, and
 * makes symbolic links until one gets the number of the file. After a sync,
 * the link must have its target.
 *
 * Usage: ufs_mapreuse DIR (DIR is on a UFS file system that it has alone)
 */
#include <sys/mman.h>
#include <sys/stat.h>
#include <err.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define LINKS_MAX	2000
#define PAGE		4096

int
main(int argc, char **argv)
{
	char path[PATH_MAX], target[200 + 1], buf[sizeof(target)];
	struct stat st;
	ino_t ino;
	char *p;
	ssize_t n;
	int fd, i, fail = 0;

	if (argc != 2)
		errx(2, "usage: ufs_mapreuse DIR");
	alarm(60);

	/* A target that does not fit in the inode: it is in a data block. */
	memset(target, 't', sizeof(target) - 1);
	target[sizeof(target) - 1] = '\0';

	snprintf(path, sizeof(path), "%s/file", argv[1]);
	if ((fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0644)) < 0 ||
	    ftruncate(fd, PAGE) != 0 || fstat(fd, &st) != 0)
		err(2, "%s", path);
	ino = st.st_ino;
	p = mmap(NULL, PAGE, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	if (p == MAP_FAILED)
		err(2, "mmap");
	memset(p, 'B', PAGE);
	if (munmap(p, PAGE) != 0 || close(fd) != 0 || unlink(path) != 0)
		err(2, "munmap, close or unlink");

	for (i = 0; i < LINKS_MAX; i++) {
		snprintf(path, sizeof(path), "%s/l%d", argv[1], i);
		if (symlink(target, path) != 0 || lstat(path, &st) != 0)
			err(2, "%s", path);
		if (st.st_ino == ino)
			break;
	}
	if (i == LINKS_MAX)
		errx(2, "no symbolic link got the number %llu of the file",
		    (unsigned long long)ino);

	sync();
	if ((n = readlink(path, buf, sizeof(buf))) < 0)
		err(2, "readlink %s", path);
	if (n != (ssize_t)strlen(target) || memcmp(buf, target, n) != 0) {
		printf("FAIL: the symbolic link with the number of the removed "
		    "file has the data of its mapping: \"%.16s...\" "
		    "(%zd bytes)\n", buf, n);
		fail = 1;
	}
	if (!fail)
		printf("ok: link %d has the number %llu and its own target\n",
		    i, (unsigned long long)ino);
	return fail;
}
