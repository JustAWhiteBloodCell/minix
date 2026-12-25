/*
 * lookup_held: opens, creates, renames and stats in one directory, from
 * many processes at the same time, while an inotify watch is on the
 * directory.
 *
 * It checks that all processes end their loops: VFS does not stop and
 * does not panic. readlink(2) of a symbolic link is in the loops too.
 *
 * Root causes that it shows if it fails (VFS stops, or VFS panics):
 * - last_dir() of VFS looks up the directory and then the last name of the
 *   path, which is on the same file system. A lookup in shared mode
 *   (l_parallel) takes a read-only lock on the vmnt, which has no owner, so
 *   tll_lock() cannot see that the thread has it. If the lookup of the last
 *   name then ran in exclusive mode, it asked for a read-serialized lock on
 *   the same vmnt, and waited behind a different thread in the queue of the
 *   lock: that thread waited for the read-only lock of the first thread.
 * - A lookup out of shared mode gets its read-only vmnt lock from a
 *   downgrade of a read-serialized lock. Between the downgrade and the lock
 *   of the vnode, a rename got the read-serialized lock and the lock of the
 *   directory, and waited for the readers of the vmnt (upgrade_vmnt_lock()).
 *   The lookup kept its read-only lock while it waited for the directory.
 *   use_vnode() gave the vmnt lock back only for lookups in shared mode.
 * - When the first lookup of last_dir() gave the vmnt lock back, the second
 *   lookup asked for it again while it had the lock of the directory: the
 *   wrong order.
 * - parent_put() of the inotify code cleared the directory entry of an open
 *   file after put_vnode(), which can block. inotify_open() took the free
 *   entry in that time, and lost its directory: put_vnode(NULL) panicked.
 * - With the vmnt lock given back, the vmnt of a lookup is NULL. Callers
 *   such as do_rdlink() unlocked it without a check: unlock_vmnt(NULL)
 *   panicked.
 * inotify_open() does last_dir() with VMNT_READ for each open while a watch
 * exists, thus the FreeBSD LXQt session stopped in its start.
 *
 * It writes a FAIL: line for each failure and exits with status 1 if a
 * check fails.
 */
#include <sys/types.h>
#include <sys/inotify.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define NR_OPENERS	6
#define NR_RENAMERS	3
#define NR_STATTERS	3
#define SECONDS		8

static char dir[64];

static void
opener(int n)
{
	char name[96];
	int fd;

	snprintf(name, sizeof(name), "%s/o%d", dir, n);
	while (1) {
		if ((fd = open(name, O_RDWR | O_CREAT, 0644)) >= 0) {
			(void) write(fd, "x", 1);
			close(fd);
		}
	}
}

static void
renamer(int n)
{
	char a[96], b[96], d[96];
	int fd;

	snprintf(a, sizeof(a), "%s/r%d.tmp", dir, n);
	snprintf(b, sizeof(b), "%s/r%d", dir, n);
	snprintf(d, sizeof(d), "%s/d%d", dir, n);
	while (1) {
		if ((fd = open(a, O_WRONLY | O_CREAT | O_TRUNC, 0644)) >= 0)
			close(fd);
		(void) rename(a, b);
		(void) mkdir(d, 0755);
		(void) rmdir(d);
	}
}

static void
statter(int n)
{
	char name[96], link[96], buf[96];
	struct stat st;

	snprintf(name, sizeof(name), "%s/o%d", dir, n);
	snprintf(link, sizeof(link), "%s/l%d", dir, n);
	(void) symlink(name, link);
	while (1) {
		(void) stat(name, &st);
		(void) readlink(link, buf, sizeof(buf));
		(void) lstat(link, &st);
		(void) access(dir, R_OK);
		(void) stat(dir, &st);
	}
}

int
main(void)
{
	pid_t pids[NR_OPENERS + NR_RENAMERS + NR_STATTERS];
	int i, n, fd, wd, status, failed = 0;
	char cmd[128];

	snprintf(dir, sizeof(dir), "/tmp/lookup_held.%d", (int) getpid());
	if (mkdir(dir, 0755) != 0) {
		printf("FAIL: mkdir %s: %s\n", dir, strerror(errno));
		return 1;
	}
	if ((fd = inotify_init1(IN_NONBLOCK)) < 0 ||
	    (wd = inotify_add_watch(fd, dir, IN_ALL_EVENTS)) < 0) {
		printf("FAIL: inotify: %s\n", strerror(errno));
		return 1;
	}

	n = 0;
	for (i = 0; i < NR_OPENERS + NR_RENAMERS + NR_STATTERS; i++) {
		if ((pids[n] = fork()) == 0) {
			/* A child that does not end is a failure: the alarm
			 * ends it only if VFS still works.
			 */
			alarm(SECONDS + 60);
			if (i < NR_OPENERS)
				opener(i);
			else if (i < NR_OPENERS + NR_RENAMERS)
				renamer(i);
			else
				statter(i - NR_OPENERS - NR_RENAMERS);
			_exit(0);
		}
		if (pids[n] > 0)
			n++;
	}

	/* The events are of no interest; empty the buffer now and then. */
	for (i = 0; i < SECONDS * 10; i++) {
		char buf[4096];

		while (read(fd, buf, sizeof(buf)) > 0)
			;
		usleep(100000);
	}

	alarm(60);
	for (i = 0; i < n; i++)
		kill(pids[i], SIGTERM);
	for (i = 0; i < n; i++) {
		if (waitpid(pids[i], &status, 0) != pids[i] ||
		    !WIFSIGNALED(status) || WTERMSIG(status) != SIGTERM) {
			printf("FAIL: process %d did not end its loop "
			    "(status 0x%x)\n", i, status);
			failed = 1;
		}
	}
	alarm(0);

	close(fd);
	snprintf(cmd, sizeof(cmd), "rm -rf %s", dir);
	(void) system(cmd);
	if (!failed)
		printf("lookup_held: OK\n");
	return failed;
}
