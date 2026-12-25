/*
 * inotify: inotify(7) of VFS, as the GIO file monitors of a FreeBSD 15
 * LXQt use it through the shim. The same source is a program of the fbsd
 * suite (harness/guest/fbsd/inotify.c).
 *
 * It checks that:
 * - inotify_init1() takes IN_NONBLOCK and IN_CLOEXEC, and a read with no
 *   events fails with EAGAIN;
 * - inotify_add_watch() takes IN_UNMOUNT in the mask, as GIO gives it, and
 *   refuses a mask with no events;
 * - a watch of a directory gets IN_CREATE, IN_OPEN, IN_MODIFY and
 *   IN_CLOSE_WRITE with the name of the file, and FIONREAD and select(2)
 *   see the events;
 * - a watch of a file gets IN_ATTRIB from chmod(2);
 * - a rename gives IN_MOVED_FROM and IN_MOVED_TO with one cookie, and
 *   IN_MOVE_SELF to the watch of the file;
 * - unlink(2) gives IN_DELETE to the directory, and IN_DELETE_SELF and
 *   IN_IGNORED to the watch of the file;
 * - mkdir(2) gives IN_CREATE | IN_ISDIR;
 * - IN_ONESHOT gives one event and IN_IGNORED;
 * - IN_MASK_CREATE fails with EEXIST on a watched file, IN_ONLYDIR fails
 *   with ENOTDIR on a file, inotify_rm_watch() gives IN_IGNORED and then
 *   fails with EINVAL;
 * - a read that waits gets the event of a different process;
 * - a full event buffer ends with one IN_Q_OVERFLOW event.
 *
 * Root cause that it shows if it fails: VFS had no inotify, and the shim
 * refused __specialfd(SPECIALFD_INOTIFY). Also, inotify_add_watch() of VFS
 * refused the mask of GIO, which has IN_UNMOUNT. GIO of FreeBSD 15 uses only the
 * inotify of the kernel; without it, it had no file monitor, and the LXQt
 * desktop and file manager did not see new files.
 *
 * It writes a FAIL: line for each failure and exits with status 1 if a
 * check fails.
 */
#include <sys/types.h>
#include <sys/inotify.h>
#include <sys/ioctl.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <sys/wait.h>

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int fail;

#define CHECK(cond, ...) do {						\
	if (!(cond)) {							\
		printf("FAIL: ");					\
		printf(__VA_ARGS__);					\
		printf("\n");						\
		fail = 1;						\
	}								\
} while (0)

#define MAXEV	2048

struct ev {
	int wd;
	uint32_t mask;
	uint32_t cookie;
	char name[NAME_MAX + 1];
};

static struct ev evs[MAXEV];
static char buf[65536];

/* Read all events of 'fd' (non-blocking) into 'evs'. Return the count. */
static int
get_events(int fd)
{
	struct inotify_event *ie;
	ssize_t n;
	size_t off;
	int count = 0;

	for (;;) {
		n = read(fd, buf, sizeof(buf));
		if (n < 0) {
			CHECK(errno == EAGAIN, "read: %s", strerror(errno));
			return count;
		}
		for (off = 0; off < (size_t) n; off += sizeof(*ie) + ie->len) {
			ie = (struct inotify_event *) &buf[off];
			if (count >= MAXEV) continue;
			evs[count].wd = ie->wd;
			evs[count].mask = ie->mask;
			evs[count].cookie = ie->cookie;
			if (ie->len > 0)
				strlcpy(evs[count].name, ie->name,
				    sizeof(evs[count].name));
			else
				evs[count].name[0] = '\0';
			count++;
		}
	}
}

/* Find the event 'mask' of watch 'wd' with name 'name' (NULL: no name). */
static struct ev *
find(int count, int wd, uint32_t mask, const char *name)
{
	int i;

	for (i = 0; i < count; i++)
		if (evs[i].wd == wd && evs[i].mask == mask &&
		    strcmp(evs[i].name, name != NULL ? name : "") == 0)
			return &evs[i];
	return NULL;
}

static void
show(int count)
{
	int i;

	for (i = 0; i < count; i++)
		printf("  event wd %d mask %#x cookie %u name \"%s\"\n",
		    evs[i].wd, evs[i].mask, evs[i].cookie, evs[i].name);
}

int
main(void)
{
	char dir[] = "/tmp/inotify.XXXXXX";
	char path[PATH_MAX], path2[PATH_MAX];
	struct ev *a, *b;
	struct timeval tv;
	fd_set rfds;
	int fd, wd, wd2, wd3, f, n, i, avail, status;
	pid_t pid;

	alarm(60);

	if (mkdtemp(dir) == NULL) {
		printf("FAIL: mkdtemp: %s\n", strerror(errno));
		return 1;
	}

	/* inotify_init1() and an empty descriptor. */
	fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
	if (fd < 0) {
		printf("FAIL: inotify_init1: %s\n", strerror(errno));
		return 1;
	}
	CHECK(fcntl(fd, F_GETFD) & FD_CLOEXEC, "no FD_CLOEXEC");
	CHECK(fcntl(fd, F_GETFL) & O_NONBLOCK, "no O_NONBLOCK");
	CHECK(read(fd, buf, sizeof(buf)) < 0 && errno == EAGAIN,
	    "read of an empty descriptor: %s", strerror(errno));
	CHECK(inotify_init1(0x40000000) < 0 && errno == EINVAL,
	    "inotify_init1 with a bad flag");

	/* A watch of a directory. */
	wd = inotify_add_watch(fd, dir, IN_ALL_EVENTS);
	CHECK(wd > 0, "inotify_add_watch dir: %s", strerror(errno));
	CHECK(inotify_add_watch(fd, dir, IN_ALL_EVENTS) == wd,
	    "second add of the same file gave a different watch");
	CHECK(inotify_add_watch(fd, dir, IN_ALL_EVENTS | IN_UNMOUNT |
	    IN_ONLYDIR) == wd, "a mask with IN_UNMOUNT: %s", strerror(errno));
	CHECK(inotify_add_watch(fd, dir, IN_UNMOUNT) < 0 && errno == EINVAL,
	    "a mask with no events");

	snprintf(path, sizeof(path), "%s/f", dir);
	f = open(path, O_CREAT | O_WRONLY, 0644);
	CHECK(f >= 0, "open: %s", strerror(errno));
	CHECK(write(f, "hello", 5) == 5, "write");

	FD_ZERO(&rfds);
	FD_SET(fd, &rfds);
	tv.tv_sec = 2;
	tv.tv_usec = 0;
	CHECK(select(fd + 1, &rfds, NULL, NULL, &tv) == 1 &&
	    FD_ISSET(fd, &rfds), "select does not see the events");
	avail = -1;
	CHECK(ioctl(fd, FIONREAD, &avail) == 0 && avail > 0,
	    "FIONREAD: %d (%s)", avail, strerror(errno));

	close(f);
	n = get_events(fd);
	CHECK(find(n, wd, IN_CREATE, "f") != NULL, "no IN_CREATE f");
	CHECK(find(n, wd, IN_OPEN, "f") != NULL, "no IN_OPEN f");
	CHECK(find(n, wd, IN_MODIFY, "f") != NULL, "no IN_MODIFY f");
	CHECK(find(n, wd, IN_CLOSE_WRITE, "f") != NULL, "no IN_CLOSE_WRITE f");
	if (fail) show(n);

	/* A watch of a file. */
	wd2 = inotify_add_watch(fd, path, IN_ALL_EVENTS);
	CHECK(wd2 > 0 && wd2 != wd, "inotify_add_watch file: %s",
	    strerror(errno));
	CHECK(inotify_add_watch(fd, path, IN_ATTRIB | IN_MASK_CREATE) < 0 &&
	    errno == EEXIST, "IN_MASK_CREATE on a watched file");
	CHECK(inotify_add_watch(fd, path, IN_ATTRIB | IN_ONLYDIR) < 0 &&
	    errno == ENOTDIR, "IN_ONLYDIR on a file");
	CHECK(chmod(path, 0600) == 0, "chmod");
	n = get_events(fd);
	CHECK(find(n, wd2, IN_ATTRIB, NULL) != NULL, "no IN_ATTRIB of chmod");

	/* Rename. */
	snprintf(path2, sizeof(path2), "%s/g", dir);
	CHECK(rename(path, path2) == 0, "rename");
	n = get_events(fd);
	a = find(n, wd, IN_MOVED_FROM, "f");
	b = find(n, wd, IN_MOVED_TO, "g");
	CHECK(a != NULL && b != NULL, "no IN_MOVED_FROM f or IN_MOVED_TO g");
	if (a != NULL && b != NULL)
		CHECK(a->cookie != 0 && a->cookie == b->cookie,
		    "cookies %u %u", a->cookie, b->cookie);
	CHECK(find(n, wd2, IN_MOVE_SELF, NULL) != NULL, "no IN_MOVE_SELF");

	/* Unlink. */
	CHECK(unlink(path2) == 0, "unlink");
	n = get_events(fd);
	CHECK(find(n, wd, IN_DELETE, "g") != NULL, "no IN_DELETE g");
	CHECK(find(n, wd2, IN_DELETE_SELF, NULL) != NULL, "no IN_DELETE_SELF");
	CHECK(find(n, wd2, IN_IGNORED, NULL) != NULL,
	    "no IN_IGNORED after IN_DELETE_SELF");
	CHECK(inotify_rm_watch(fd, wd2) < 0 && errno == EINVAL,
	    "rm_watch of a removed watch");

	/* Mkdir. */
	snprintf(path, sizeof(path), "%s/sub", dir);
	CHECK(mkdir(path, 0755) == 0, "mkdir");
	n = get_events(fd);
	CHECK(find(n, wd, IN_CREATE | IN_ISDIR, "sub") != NULL,
	    "no IN_CREATE|IN_ISDIR sub");

	/* IN_ONESHOT. */
	wd3 = inotify_add_watch(fd, path, IN_CREATE | IN_ONESHOT);
	CHECK(wd3 > 0, "oneshot add: %s", strerror(errno));
	snprintf(path2, sizeof(path2), "%s/a", path);
	close(open(path2, O_CREAT | O_WRONLY, 0644));
	snprintf(path2, sizeof(path2), "%s/b", path);
	close(open(path2, O_CREAT | O_WRONLY, 0644));
	n = get_events(fd);
	CHECK(find(n, wd3, IN_CREATE, "a") != NULL, "no oneshot IN_CREATE a");
	CHECK(find(n, wd3, IN_CREATE, "b") == NULL, "oneshot gave a second "
	    "event");
	CHECK(find(n, wd3, IN_IGNORED, NULL) != NULL, "no oneshot IN_IGNORED");

	/* inotify_rm_watch(). */
	CHECK(inotify_rm_watch(fd, wd) == 0, "rm_watch: %s", strerror(errno));
	n = get_events(fd);
	CHECK(find(n, wd, IN_IGNORED, NULL) != NULL, "no IN_IGNORED of rm");
	CHECK(inotify_rm_watch(fd, wd) < 0 && errno == EINVAL,
	    "second rm_watch");
	close(fd);

	/* A read that waits. */
	fd = inotify_init();
	CHECK(fd >= 0, "inotify_init: %s", strerror(errno));
	wd = inotify_add_watch(fd, dir, IN_CREATE);
	CHECK(wd > 0, "add for the read that waits");
	pid = fork();
	if (pid == 0) {
		usleep(200000);
		snprintf(path, sizeof(path), "%s/child", dir);
		close(open(path, O_CREAT | O_WRONLY, 0644));
		_exit(0);
	}
	n = (int) read(fd, buf, sizeof(buf));
	CHECK(n > (int) sizeof(struct inotify_event) &&
	    strcmp(((struct inotify_event *) buf)->name, "child") == 0,
	    "read that waits: %d %s", n, n < 0 ? strerror(errno) : "");
	waitpid(pid, &status, 0);
	close(fd);

	/* Overflow. */
	fd = inotify_init1(IN_NONBLOCK);
	wd = inotify_add_watch(fd, dir, IN_CREATE);
	CHECK(wd > 0, "add for overflow");
	for (i = 0; i < 1000; i++) {
		snprintf(path, sizeof(path), "%s/o%04d", dir, i);
		close(open(path, O_CREAT | O_WRONLY, 0644));
	}
	n = get_events(fd);
	CHECK(n > 1 && n < 1000 && evs[n - 1].wd == -1 &&
	    evs[n - 1].mask == IN_Q_OVERFLOW,
	    "no IN_Q_OVERFLOW at the end (%d events)", n);
	CHECK(find(n, -1, IN_Q_OVERFLOW, NULL) == &evs[n - 1],
	    "more than one IN_Q_OVERFLOW");
	close(fd);

	/* Clean up. */
	for (i = 0; i < 1000; i++) {
		snprintf(path, sizeof(path), "%s/o%04d", dir, i);
		unlink(path);
	}
	snprintf(path, sizeof(path), "%s/child", dir);
	unlink(path);
	snprintf(path, sizeof(path), "%s/sub/a", dir);
	unlink(path);
	snprintf(path, sizeof(path), "%s/sub/b", dir);
	unlink(path);
	snprintf(path, sizeof(path), "%s/sub", dir);
	rmdir(path);
	rmdir(dir);

	if (!fail)
		printf("inotify: all checks passed\n");
	return fail;
}
