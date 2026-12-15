/*
 * Check the kqueue filters EVFILT_VNODE, EVFILT_PROC and EVFILT_SIGNAL.
 */
#include <sys/event.h>
#include <sys/stat.h>
#include <sys/wait.h>

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define ALL_NOTES (NOTE_DELETE | NOTE_WRITE | NOTE_EXTEND | NOTE_ATTRIB | \
	NOTE_LINK | NOTE_RENAME)

static int failures;

static void check(const char *title, int ok)
{
	printf("%s  %s\n", ok ? "PASS" : "FAIL", title);
	fflush(stdout);
	if (!ok)
		failures++;
}

static int change(int kq, uintptr_t ident, uint32_t filter, uint32_t flags,
	uint32_t fflags)
{
	struct kevent ev;

	EV_SET(&ev, ident, filter, flags, fflags, 0, 0);
	return kevent(kq, &ev, 1, NULL, 0, NULL);
}

/* Give the notes of one event, or 0 if there is no event. */
static uint32_t notes(int kq, struct kevent *ev)
{
	struct timespec ts = { 0, 0 };

	if (kevent(kq, NULL, 0, ev, 1, &ts) != 1)
		return 0;
	return ev->fflags;
}

/* Wait up to 5 seconds for one event. */
static int wait_event(int kq, struct kevent *ev)
{
	struct timespec ts = { 5, 0 };

	return kevent(kq, NULL, 0, ev, 1, &ts);
}

static void test_vnode(int kq)
{
	char dir[] = "/tmp/kqnotes.XXXXXX", file[64], other[64], link2[64];
	char sub[64];
	struct kevent ev;
	int fd, dfd, p[2];

	mkdtemp(dir);
	snprintf(file, sizeof(file), "%s/file", dir);
	snprintf(other, sizeof(other), "%s/other", dir);
	snprintf(link2, sizeof(link2), "%s/link", dir);
	snprintf(sub, sizeof(sub), "%s/sub", dir);

	fd = open(file, O_RDWR | O_CREAT, 0644);
	check("EV_ADD of EVFILT_VNODE on a file",
	    change(kq, fd, EVFILT_VNODE, EV_ADD | EV_CLEAR, ALL_NOTES) == 0);
	check("no event without a change", notes(kq, &ev) == 0);

	write(fd, "data", 4);
	check("write gives NOTE_WRITE and NOTE_EXTEND",
	    notes(kq, &ev) == (NOTE_WRITE | NOTE_EXTEND) &&
	    ev.ident == (uintptr_t)fd && ev.filter == EVFILT_VNODE);
	check("EV_CLEAR clears the notes", notes(kq, &ev) == 0);
	pwrite(fd, "D", 1, 0);
	check("a write in the file gives NOTE_WRITE only",
	    notes(kq, &ev) == NOTE_WRITE);
	ftruncate(fd, 1);
	check("ftruncate to a smaller size gives NOTE_ATTRIB and NOTE_WRITE",
	    notes(kq, &ev) == (NOTE_ATTRIB | NOTE_WRITE));
	fchmod(fd, 0600);
	check("fchmod gives NOTE_ATTRIB", notes(kq, &ev) == NOTE_ATTRIB);
	chmod(file, 0644);
	check("chmod gives NOTE_ATTRIB", notes(kq, &ev) == NOTE_ATTRIB);
	link(file, link2);
	check("link gives NOTE_LINK", notes(kq, &ev) == NOTE_LINK);
	unlink(link2);
	check("unlink of a name gives NOTE_DELETE",
	    notes(kq, &ev) == NOTE_DELETE);
	rename(file, other);
	check("rename gives NOTE_RENAME", notes(kq, &ev) == NOTE_RENAME);

	/* Only the notes in fflags. */
	change(kq, fd, EVFILT_VNODE, EV_ADD | EV_CLEAR, NOTE_DELETE);
	write(fd, "more", 4);
	check("a note that fflags does not have gives no event",
	    notes(kq, &ev) == 0);
	unlink(other);
	check("unlink of the last name gives NOTE_DELETE",
	    notes(kq, &ev) == NOTE_DELETE);
	close(fd);
	check("close removes the EVFILT_VNODE event",
	    notes(kq, &ev) == 0 &&
	    change(kq, fd, EVFILT_VNODE, EV_DELETE, 0) == -1);

	/* A directory. */
	dfd = open(dir, O_RDONLY);
	check("EV_ADD of EVFILT_VNODE on a directory",
	    change(kq, dfd, EVFILT_VNODE, EV_ADD | EV_CLEAR, ALL_NOTES) == 0);
	close(open(file, O_RDWR | O_CREAT, 0644));
	check("a new file gives NOTE_WRITE on the directory",
	    notes(kq, &ev) == NOTE_WRITE);
	mkdir(sub, 0755);
	check("mkdir gives NOTE_WRITE and NOTE_LINK on the directory",
	    notes(kq, &ev) == (NOTE_WRITE | NOTE_LINK));
	rmdir(sub);
	check("rmdir gives NOTE_WRITE and NOTE_LINK on the directory",
	    notes(kq, &ev) == (NOTE_WRITE | NOTE_LINK));
	unlink(file);
	check("unlink gives NOTE_WRITE on the directory",
	    notes(kq, &ev) == NOTE_WRITE);

	/* Without EV_CLEAR, the notes stay. */
	change(kq, dfd, EVFILT_VNODE, EV_ADD, NOTE_DELETE);
	rmdir(dir);
	check("rmdir gives NOTE_DELETE on the directory",
	    notes(kq, &ev) == NOTE_DELETE);
	check("without EV_CLEAR, the event comes again",
	    notes(kq, &ev) == NOTE_DELETE);
	close(dfd);

	pipe(p);
	errno = 0;
	check("EVFILT_VNODE on a pipe: EINVAL",
	    change(kq, p[0], EVFILT_VNODE, EV_ADD, NOTE_WRITE) == -1 &&
	    errno == EINVAL);
	close(p[0]);
	close(p[1]);
}

static void test_proc(int kq)
{
	struct kevent ev, evs[4];
	int p[2], n, i, status, got_fork, got_child, got_exit;
	pid_t pid, me, child;
	char c;

	errno = 0;
	check("EVFILT_PROC on a process that is not there: ESRCH",
	    change(kq, 30000, EVFILT_PROC, EV_ADD, NOTE_EXIT) == -1 &&
	    errno == ESRCH);

	/* The child waits until the parent watches it. */
	pipe(p);
	if ((pid = fork()) == 0) {
		read(p[0], &c, 1);
		execl("/bin/sh", "sh", "-c", "exit 3", (char *)NULL);
		_exit(99);
	}
	check("EV_ADD of EVFILT_PROC",
	    change(kq, pid, EVFILT_PROC, EV_ADD,
	    NOTE_EXIT | NOTE_EXEC | NOTE_FORK) == 0);
	write(p[1], "x", 1);
	close(p[0]);
	close(p[1]);

	n = wait_event(kq, &ev);
	if (n == 1 && ev.fflags == NOTE_EXEC)
		n = wait_event(kq, &ev);
	else
		check("exec gives NOTE_EXEC", 0);
	check("exit gives NOTE_EXIT, EV_EOF and the wait status",
	    n == 1 && ev.ident == (uintptr_t)pid &&
	    (ev.fflags & NOTE_EXIT) && (ev.flags & EV_EOF) &&
	    WIFEXITED(ev.data) && WEXITSTATUS(ev.data) == 3);
	check("the event goes after the exit",
	    change(kq, pid, EVFILT_PROC, EV_DELETE, 0) == -1 &&
	    errno == ENOENT);
	waitpid(pid, &status, 0);
	check("waitpid gives the same status",
	    WIFEXITED(status) && WEXITSTATUS(status) == 3);

	/* NOTE_TRACK: the kqueue gets an event for the child. */
	me = getpid();
	check("EV_ADD of EVFILT_PROC with NOTE_TRACK on itself",
	    change(kq, me, EVFILT_PROC, EV_ADD, NOTE_FORK | NOTE_TRACK |
	    NOTE_EXIT) == 0);
	if ((child = fork()) == 0) {
		usleep(100000);
		_exit(0);
	}
	got_fork = got_child = got_exit = 0;
	for (i = 0; i < 6 && !(got_fork && got_child && got_exit); i++) {
		struct timespec ts = { 2, 0 };

		n = kevent(kq, NULL, 0, evs, 4, &ts);
		while (n-- > 0) {
			if (evs[n].ident == (uintptr_t)me &&
			    (evs[n].fflags & NOTE_FORK) &&
			    evs[n].data == child)
				got_fork = 1;
			if (evs[n].ident == (uintptr_t)child &&
			    (evs[n].fflags & NOTE_CHILD) &&
			    evs[n].data == me)
				got_child = 1;
			if (evs[n].ident == (uintptr_t)child &&
			    (evs[n].fflags & NOTE_EXIT))
				got_exit = 1;
		}
	}
	check("NOTE_FORK gives the ID of the child", got_fork);
	check("NOTE_TRACK gives NOTE_CHILD with the ID of the parent",
	    got_child);
	check("NOTE_TRACK: the child gives NOTE_EXIT", got_exit);
	waitpid(child, &status, 0);
	change(kq, me, EVFILT_PROC, EV_DELETE, 0);
}

static void on_usr2(int sig)
{
	(void)sig;
}

static void test_signal(int kq)
{
	struct kevent ev;
	sigset_t set;
	int n;

	errno = 0;
	check("EVFILT_SIGNAL with signal 0: EINVAL",
	    change(kq, 0, EVFILT_SIGNAL, EV_ADD, 0) == -1 && errno == EINVAL);

	signal(SIGUSR1, SIG_IGN);
	check("EV_ADD of EVFILT_SIGNAL",
	    change(kq, SIGUSR1, EVFILT_SIGNAL, EV_ADD, 0) == 0);
	check("no event without a signal", notes(kq, &ev) == 0 &&
	    kevent(kq, NULL, 0, &ev, 1, &(struct timespec){ 0, 0 }) == 0);
	kill(getpid(), SIGUSR1);
	kill(getpid(), SIGUSR1);
	n = wait_event(kq, &ev);
	check("an ignored signal counts", n == 1 &&
	    ev.ident == SIGUSR1 && ev.filter == EVFILT_SIGNAL &&
	    ev.data == 2);
	check("the count clears after the report",
	    kevent(kq, NULL, 0, &ev, 1, &(struct timespec){ 0, 0 }) == 0);

	/* A caught signal and a blocked signal count too. */
	signal(SIGUSR2, on_usr2);
	change(kq, SIGUSR2, EVFILT_SIGNAL, EV_ADD, 0);
	kill(getpid(), SIGUSR2);
	n = wait_event(kq, &ev);
	check("a caught signal counts once", n == 1 && ev.ident == SIGUSR2 &&
	    ev.data == 1);
	sigemptyset(&set);
	sigaddset(&set, SIGUSR2);
	sigprocmask(SIG_BLOCK, &set, NULL);
	kill(getpid(), SIGUSR2);
	n = wait_event(kq, &ev);
	check("a blocked signal counts", n == 1 && ev.ident == SIGUSR2 &&
	    ev.data == 1);
	sigprocmask(SIG_UNBLOCK, &set, NULL);
	check("the delivery of a blocked signal does not count again",
	    kevent(kq, NULL, 0, &ev, 1, &(struct timespec){ 0, 300000000 })
	    == 0);

	check("EV_DELETE of EVFILT_SIGNAL",
	    change(kq, SIGUSR1, EVFILT_SIGNAL, EV_DELETE, 0) == 0);
	kill(getpid(), SIGUSR1);
	check("no event after EV_DELETE",
	    kevent(kq, NULL, 0, &ev, 1, &(struct timespec){ 0, 300000000 })
	    == 0);
}

int main(void)
{
	int kq;

	if ((kq = kqueue()) < 0) {
		printf("FAIL  kqueue\n");
		return 1;
	}
	test_vnode(kq);
	test_proc(kq);
	test_signal(kq);
	close(kq);

	printf("%s\n", failures ? "FAILED" : "all checks passed");
	return failures != 0;
}
