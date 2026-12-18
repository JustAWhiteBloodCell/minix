/*
 * The user IDs, the group IDs, the groups and the session belong to the
 * process, not to a thread (POSIX).
 *
 * PM and VFS have a slot for each thread, and each slot has a copy of the
 * IDs. A change in one thread must apply to all threads: getuid() in the
 * main thread (PM), and the owner of a file that the main thread makes
 * (VFS). Run as root.
 */
#include <sys/stat.h>
#include <sys/wait.h>

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define FILE_NAME	"/tmp/thrids.file"

static int failures;

static void
check(int ok, const char *title)
{
	printf("%s  %s\n", ok ? "PASS" : "FAIL", title);
	if (!ok)
		failures++;
}

static void *
set_groups(void *arg)
{
	gid_t g[2] = { 5, 6 };

	return (void *)(long)(setgroups(2, g) == 0);
}

static void *
set_ids(void *arg)
{
	return (void *)(long)(setgid(5) == 0 && setuid(2) == 0);
}

static void *
set_sid(void *arg)
{
	return (void *)(long)(setsid() != -1);
}

/* In a child: a thread drops root; the main thread checks. */
static int
ids_child(void)
{
	pthread_t t;
	void *r;
	struct stat st;
	gid_t g[4];
	int fd, ok;

	pthread_create(&t, NULL, set_groups, NULL);
	pthread_join(t, &r);
	ok = r != NULL && getgroups(4, g) == 2 && g[0] == 5 && g[1] == 6;
	printf("%s  setgroups in a thread changes the groups of the main "
	    "thread\n", ok ? "PASS" : "FAIL");
	if (!ok)
		return 1;

	pthread_create(&t, NULL, set_ids, NULL);
	pthread_join(t, &r);
	if (r == NULL) {
		printf("FAIL  setuid and setgid in a thread (%s)\n",
		    strerror(errno));
		return 1;
	}
	ok = getuid() == 2 && geteuid() == 2 && getgid() == 5 &&
	    getegid() == 5;
	printf("%s  setuid and setgid in a thread change the IDs of the main "
	    "thread\n", ok ? "PASS" : "FAIL");
	if (!ok)
		return 1;

	unlink(FILE_NAME);
	if ((fd = open(FILE_NAME, O_CREAT | O_WRONLY | O_EXCL, 0644)) < 0 ||
	    fstat(fd, &st) != 0)
		ok = 0;
	else
		ok = st.st_uid == 2 && st.st_gid == 5;
	printf("%s  a file of the main thread has the owner that setuid in a "
	    "thread set\n", ok ? "PASS" : "FAIL");
	return ok ? 0 : 1;
}

/* In a child that is not a group leader: a thread makes a new session. */
static int
sid_child(void)
{
	pthread_t t;
	void *r;
	int ok;

	pthread_create(&t, NULL, set_sid, NULL);
	pthread_join(t, &r);
	if (r == NULL) {
		printf("FAIL  setsid in a thread (%s)\n", strerror(errno));
		return 1;
	}
	ok = getsid(0) == getpid() && getpgrp() == getpid();
	printf("%s  setsid in a thread makes the process a session leader\n",
	    ok ? "PASS" : "FAIL");
	if (!ok)
		return 1;
	ok = open("/dev/tty", O_RDWR) < 0;
	printf("%s  after setsid in a thread, the main thread has no "
	    "controlling terminal\n", ok ? "PASS" : "FAIL");
	return ok ? 0 : 1;
}

static int
run(int (*fn)(void))
{
	pid_t pid;
	int status;

	fflush(stdout);
	if ((pid = fork()) == 0)
		_exit(fn());
	return waitpid(pid, &status, 0) == pid && WIFEXITED(status) &&
	    WEXITSTATUS(status) == 0;
}

int
main(void)
{
	if (getuid() != 0) {
		printf("FAIL  the test must run as root\n");
		return 1;
	}
	if (!run(ids_child))
		failures++;
	if (!run(sid_child))
		failures++;
	unlink(FILE_NAME);
	return failures != 0;
}
