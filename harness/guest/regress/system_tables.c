/*
 * The system-wide tables of the servers hold as many objects as a desktop
 * session needs.
 *
 * Root cause: the servers had small fixed tables for all processes together:
 * VFS 2048 vnodes (files in use) and 8 fcntl(2) locks, PFS 512 pipes, PTY 32
 * pseudo terminals, UDS 256 UNIX domain sockets, SHMFS 256 POSIX shared
 * memory objects, IPC 10 semaphore sets, 40 message queues and 128 POSIX
 * semaphores, VFS 64 kqueues and 1024 kqueue events, and VFS 64 inotify
 * descriptors, 1024 watches and 256 open files in watched directories. A
 * program that made one more object got ENFILE, ENOLCK, EAGAIN, EMFILE or
 * ENOSPC, and a file opened after the 256th in a watched directory gave no
 * events to the watch of the directory. FreeBSD and Linux have limits that are 10 to 1000 times
 * larger, or no fixed limit.
 *
 * Each check makes more objects than the old table had. Because a process can
 * have at most OPEN_MAX descriptors, the checks for descriptors use more than
 * one process. Each child makes its objects, tells the parent how many it
 * made, and keeps them until the parent ends it.
 */
#include <sys/event.h>
#include <sys/inotify.h>
#include <sys/ipc.h>
#include <sys/mman.h>
#include <sys/msg.h>
#include <sys/sem.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>

#include <errno.h>
#include <fcntl.h>
#include <semaphore.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define DIR		"/usr/tmp/system_tables"
#define MAX_CHILDREN	16

static int failures;

static void
fail(const char *what, int have, int want)
{
	printf("FAIL: %s: %d of %d (errno %d)\n", what, have, want, errno);
	failures++;
}

/* Make 'count' objects in each of 'nchild' processes with 'make' (which
 * gives the number that it made), and give the sum.
 */
static int
spread(int nchild, int count, int (*make)(int child, int count))
{
	pid_t pids[MAX_CHILDREN];
	int p[2], i, n, total = 0;

	if (pipe(p) != 0) {
		printf("FAIL: pipe for the results (errno %d)\n", errno);
		failures++;
		return 0;
	}
	for (i = 0; i < nchild; i++) {
		if ((pids[i] = fork()) == 0) {
			close(p[0]);
			alarm(120);
			n = make(i, count);
			(void)write(p[1], &n, sizeof(n));
			for (;;)
				pause();
		}
	}
	close(p[1]);
	for (i = 0; i < nchild; i++) {
		if (read(p[0], &n, sizeof(n)) != sizeof(n))
			break;
		total += n;
	}
	close(p[0]);
	for (i = 0; i < nchild; i++) {
		if (pids[i] > 0) {
			kill(pids[i], SIGKILL);
			waitpid(pids[i], NULL, 0);
		}
	}
	return total;
}

static int
make_files(int child, int count)
{
	char path[64];
	int i;

	for (i = 0; i < count; i++) {
		snprintf(path, sizeof(path), DIR "/f%d", child * count + i);
		if (open(path, O_RDONLY) < 0)
			break;
	}
	return i;
}

static int
make_pipes(int child, int count)
{
	int i, p[2];

	(void)child;
	for (i = 0; i < count; i++)
		if (pipe(p) != 0)
			break;
	return i;
}

static int
make_ptys(int child, int count)
{
	int i;

	(void)child;
	for (i = 0; i < count; i++)
		if (open("/dev/ptmx", O_RDWR | O_NOCTTY) < 0)
			break;
	return i;
}

static int
make_socketpairs(int child, int count)
{
	int i, sv[2];

	(void)child;
	for (i = 0; i < count; i++)
		if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) != 0)
			break;
	return i;
}

/* More vnodes in use than the old table of VFS had (2048). */
static void
check_files(void)
{
	const int nchild = 12, count = 220;
	char path[64];
	int i, fd, n;

	(void)mkdir(DIR, 0755);
	for (i = 0; i < nchild * count; i++) {
		snprintf(path, sizeof(path), DIR "/f%d", i);
		if ((fd = open(path, O_WRONLY | O_CREAT, 0644)) < 0) {
			fail("create a file", i, nchild * count);
			return;
		}
		close(fd);
	}
	if ((n = spread(nchild, count, make_files)) != nchild * count)
		fail("distinct files open at the same time", n,
		    nchild * count);
	for (i = 0; i < nchild * count; i++) {
		snprintf(path, sizeof(path), DIR "/f%d", i);
		unlink(path);
	}
}

/* More fcntl(2) locks than the old table of VFS had (8), and a close that
 * releases all of them.
 */
static void
check_locks(void)
{
	const int nlocks = 256;
	struct flock fl;
	char path[64];
	pid_t pid;
	int i, fd, status;

	snprintf(path, sizeof(path), DIR "/locks");
	if ((fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0644)) < 0) {
		fail("create the lock file", 0, 1);
		return;
	}

	/* Locks on bytes 0, 2, 4, ...: no two locks merge. */
	for (i = 0; i < nlocks; i++) {
		memset(&fl, 0, sizeof(fl));
		fl.l_type = F_WRLCK;
		fl.l_whence = SEEK_SET;
		fl.l_start = i * 2;
		fl.l_len = 1;
		if (fcntl(fd, F_SETLK, &fl) != 0) {
			fail("separate fcntl locks", i, nlocks);
			break;
		}
	}

	/* A lock on all bytes from nlocks * 2, then an unlock of each second
	 * byte of it: the unlocks split the lock into pieces.
	 */
	memset(&fl, 0, sizeof(fl));
	fl.l_type = F_WRLCK;
	fl.l_whence = SEEK_SET;
	fl.l_start = nlocks * 2;
	fl.l_len = nlocks * 2;
	if (fcntl(fd, F_SETLK, &fl) != 0)
		fail("a lock on a range", 0, 1);
	for (i = 0; i < nlocks; i++) {
		fl.l_type = F_UNLCK;
		fl.l_start = nlocks * 2 + i * 2 + 1;
		fl.l_len = 1;
		if (fcntl(fd, F_SETLK, &fl) != 0) {
			fail("unlocks that split a lock", i, nlocks);
			break;
		}
	}

	/* Another process sees the locks of this process. */
	if ((pid = fork()) == 0) {
		int cfd = open(path, O_RDWR);

		alarm(60);
		memset(&fl, 0, sizeof(fl));
		fl.l_type = F_WRLCK;
		fl.l_whence = SEEK_SET;
		fl.l_start = nlocks * 2 + 2;	/* a piece that stays locked */
		fl.l_len = 1;
		if (cfd < 0 || fcntl(cfd, F_GETLK, &fl) != 0 ||
		    fl.l_type != F_WRLCK || fl.l_pid != getppid())
			_exit(1);
		fl.l_type = F_WRLCK;
		fl.l_start = nlocks * 2 + 3;	/* a byte that is unlocked */
		fl.l_len = 1;
		if (fcntl(cfd, F_SETLK, &fl) != 0)
			_exit(2);
		_exit(0);
	}
	if (waitpid(pid, &status, 0) != pid || !WIFEXITED(status) ||
	    WEXITSTATUS(status) != 0)
		fail("locks seen by another process", 0, 1);

	/* The close releases all the locks: another process locks the file. */
	close(fd);
	if ((pid = fork()) == 0) {
		int cfd = open(path, O_RDWR);

		alarm(60);
		memset(&fl, 0, sizeof(fl));
		fl.l_type = F_WRLCK;
		fl.l_whence = SEEK_SET;
		fl.l_start = 0;
		fl.l_len = 0;
		_exit(cfd >= 0 && fcntl(cfd, F_SETLK, &fl) == 0 ? 0 : 1);
	}
	if (waitpid(pid, &status, 0) != pid || !WIFEXITED(status) ||
	    WEXITSTATUS(status) != 0)
		fail("close releases the locks", 0, 1);
	unlink(path);
}

/* More pipes than the old table of PFS had (512). */
static void
check_pipes(void)
{
	const int nchild = 6, count = 120;
	int n;

	if ((n = spread(nchild, count, make_pipes)) != nchild * count)
		fail("pipes at the same time", n, nchild * count);
}

/* More pseudo terminals than the old table of PTY had (32). */
static void
check_ptys(void)
{
	const int nchild = 3, count = 20;
	int n;

	if ((n = spread(nchild, count, make_ptys)) != nchild * count)
		fail("pseudo terminals at the same time", n, nchild * count);
}

/* More UNIX domain sockets than the old table of UDS had (256). */
static void
check_sockets(void)
{
	const int nchild = 4, count = 100;
	int n;

	if ((n = spread(nchild, count, make_socketpairs)) != nchild * count)
		fail("socket pairs at the same time", n, nchild * count);
}

/* More POSIX shared memory objects than the old table of SHMFS had (256). */
static void
check_shm(void)
{
	const int count = 400;
	char name[32];
	int i, fd, made;

	for (made = 0; made < count; made++) {
		snprintf(name, sizeof(name), "/system_tables_%d", made);
		if ((fd = shm_open(name, O_RDWR | O_CREAT | O_EXCL, 0600)) < 0)
			break;
		close(fd);
	}
	if (made != count)
		fail("shared memory objects", made, count);
	for (i = 0; i < made; i++) {
		snprintf(name, sizeof(name), "/system_tables_%d", i);
		shm_unlink(name);
	}
}

/* More System V semaphore sets (10) and message queues (40), and more POSIX
 * semaphores (128) than the old tables of IPC had.
 */
static void
check_ipc(void)
{
	const int nsets = 64, nqueues = 128, nsems = 400;
	static int sets[64], queues[128];
	static sem_t *sems[400];
	char name[32];
	int i, n;

	for (n = 0; n < nsets; n++)
		if ((sets[n] = semget(IPC_PRIVATE, 4, IPC_CREAT | 0600)) < 0)
			break;
	if (n != nsets)
		fail("semaphore sets", n, nsets);
	for (i = 0; i < n; i++)
		semctl(sets[i], 0, IPC_RMID);

	for (n = 0; n < nqueues; n++)
		if ((queues[n] = msgget(IPC_PRIVATE, IPC_CREAT | 0600)) < 0)
			break;
	if (n != nqueues)
		fail("message queues", n, nqueues);
	for (i = 0; i < n; i++)
		msgctl(queues[i], IPC_RMID, NULL);

	for (n = 0; n < nsems; n++) {
		snprintf(name, sizeof(name), "/system_tables_%d", n);
		sems[n] = sem_open(name, O_CREAT | O_EXCL, 0600, 1);
		if (sems[n] == SEM_FAILED)
			break;
	}
	if (n != nsems)
		fail("named POSIX semaphores", n, nsems);
	for (i = 0; i < n; i++) {
		snprintf(name, sizeof(name), "/system_tables_%d", i);
		sem_close(sems[i]);
		sem_unlink(name);
	}
}

/* More kqueues (64) and kqueue events (1024) than the old tables of VFS had.
 */
static void
check_kqueues(void)
{
	const int nkq = 200, nevents = 4000;
	static int kqs[200];
	struct kevent kev;
	int i, n;

	for (n = 0; n < nkq; n++)
		if ((kqs[n] = kqueue()) < 0)
			break;
	if (n != nkq)
		fail("kqueues", n, nkq);
	if (n > 0) {
		for (i = 0; i < nevents; i++) {
			EV_SET(&kev, i, EVFILT_USER, EV_ADD, 0, 0, 0);
			if (kevent(kqs[0], &kev, 1, NULL, 0, NULL) != 0)
				break;
		}
		if (i != nevents)
			fail("kqueue events", i, nevents);
	}
	for (i = 0; i < n; i++)
		close(kqs[i]);
}

/* More inotify descriptors (64), watches (1024) and open files in watched
 * directories (256) than the old tables of VFS had.
 */
static void
check_inotify(void)
{
	enum { NIN = 200, NDIR = 20, NOPEN = 300 };
	static int ins[NIN], fds[NOPEN];
	char path[64], buf[4096];
	struct inotify_event *ev;
	int i, j, n, watches = 0, nfd, len, seen;

	(void)mkdir(DIR, 0755);
	for (j = 0; j < NDIR; j++) {
		snprintf(path, sizeof(path), DIR "/in%d", j);
		(void)mkdir(path, 0755);
	}
	for (n = 0; n < NIN; n++)
		if ((ins[n] = inotify_init1(IN_NONBLOCK)) < 0)
			break;
	if (n != NIN)
		fail("inotify descriptors", n, NIN);
	for (i = 0; i < n; i++) {
		for (j = 0; j < NDIR; j++) {
			snprintf(path, sizeof(path), DIR "/in%d", j);
			if (inotify_add_watch(ins[i], path, IN_MODIFY) < 0)
				break;
			watches++;
		}
		if (j != NDIR)
			break;
	}
	if (watches != n * NDIR)
		fail("inotify watches", watches, n * NDIR);
	for (i = 0; i < n; i++)
		close(ins[i]);

	/* A write to the last of many open files of a watched directory
	 * gives an event with its name to the watch of the directory.
	 */
	if ((ins[0] = inotify_init1(IN_NONBLOCK)) < 0 ||
	    inotify_add_watch(ins[0], DIR "/in0", IN_MODIFY) < 0) {
		fail("inotify watch of a directory", 0, 1);
		return;
	}
	for (nfd = 0; nfd < NOPEN; nfd++) {
		snprintf(path, sizeof(path), DIR "/in0/f%d", nfd);
		if ((fds[nfd] = open(path, O_RDWR | O_CREAT, 0644)) < 0)
			break;
	}
	if (nfd != NOPEN)
		fail("open files in a watched directory", nfd, NOPEN);
	seen = 0;
	if (nfd > 0) {
		/* The creations gave no event: the watch takes IN_MODIFY. */
		while (read(ins[0], buf, sizeof(buf)) > 0)
			;
		(void)write(fds[nfd - 1], "x", 1);
		len = (int)read(ins[0], buf, sizeof(buf));
		snprintf(path, sizeof(path), "f%d", nfd - 1);
		for (i = 0; i + (int)sizeof(*ev) <= len;
		    i += (int)sizeof(*ev) + ev->len) {
			ev = (struct inotify_event *)&buf[i];
			if ((ev->mask & IN_MODIFY) && ev->len > 0 &&
			    strcmp(ev->name, path) == 0)
				seen = 1;
		}
		if (!seen)
			fail("IN_MODIFY of the last open file of a watched "
			    "directory", 0, 1);
	}
	for (i = 0; i < nfd; i++) {
		close(fds[i]);
		snprintf(path, sizeof(path), DIR "/in0/f%d", i);
		unlink(path);
	}
	close(ins[0]);
	for (j = 0; j < NDIR; j++) {
		snprintf(path, sizeof(path), DIR "/in%d", j);
		rmdir(path);
	}
}

int
main(void)
{

	alarm(600);
	check_files();
	check_locks();
	check_pipes();
	check_ptys();
	check_sockets();
	check_shm();
	check_ipc();
	check_kqueues();
	check_inotify();
	rmdir(DIR);

	if (failures == 0)
		printf("PASS: system tables\n");
	return failures != 0;
}
