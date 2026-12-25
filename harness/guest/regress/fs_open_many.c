/*
 * A process can hold 2000 different files of one file system open at the
 * same time.
 *
 * Root cause: MFS and ext2 had a table of 512 inodes in memory (NR_INODES).
 * Each file that VFS has open, or keeps in its vnode cache, holds one of
 * them, thus the 513th file gave ENFILE, also when VFS permitted more
 * open files. VM keeps a descriptor for each mapped file, so a desktop with
 * many libraries reaches the limit. MFS and ext2 allocate the table at the
 * start, with the size from a boot parameter.
 *
 * Usage: fs_open_many DIRECTORY
 */
#include <sys/resource.h>
#include <sys/stat.h>

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define NFILES	2000

static int fds[NFILES];

int
main(int argc, char **argv)
{
	struct rlimit rl;
	char path[256];
	int i, n, failures = 0;

	if (argc != 2) {
		fprintf(stderr, "usage: fs_open_many directory\n");
		return 2;
	}
	alarm(300);

	rl.rlim_cur = rl.rlim_max = NFILES + 64;
	if (setrlimit(RLIMIT_NOFILE, &rl) != 0) {
		printf("FAIL: setrlimit of %d descriptors (errno %d)\n",
		    NFILES + 64, errno);
		return 1;
	}

	snprintf(path, sizeof(path), "%s/fs_open_many.d", argv[1]);
	(void)mkdir(path, 0755);

	for (n = 0; n < NFILES; n++) {
		snprintf(path, sizeof(path), "%s/fs_open_many.d/%d", argv[1], n);
		if ((fds[n] = open(path, O_RDWR | O_CREAT, 0644)) < 0) {
			printf("FAIL: open of file %d of %d in %s (errno %d)\n",
			    n + 1, NFILES, argv[1], errno);
			failures++;
			break;
		}
	}

	/* Each file keeps its own data while all are open. */
	for (i = 0; i < n; i++) {
		if (write(fds[i], &i, sizeof(i)) != sizeof(i)) {
			printf("FAIL: write to file %d (errno %d)\n", i, errno);
			failures++;
			break;
		}
	}
	for (i = 0; i < n && failures == 0; i++) {
		int v = -1;

		if (pread(fds[i], &v, sizeof(v), 0) != sizeof(v) || v != i) {
			printf("FAIL: file %d has %d\n", i, v);
			failures++;
		}
	}

	for (i = 0; i < n; i++) {
		close(fds[i]);
		snprintf(path, sizeof(path), "%s/fs_open_many.d/%d", argv[1], i);
		(void)unlink(path);
	}
	snprintf(path, sizeof(path), "%s/fs_open_many.d", argv[1]);
	(void)rmdir(path);

	if (failures == 0)
		printf("fs_open_many: %d files open in %s\n", n, argv[1]);
	return failures ? 1 : 0;
}
