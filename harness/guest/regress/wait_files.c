/*
 * wait(2) returns after VFS has closed the files of the child.
 *
 * Root cause: at the exit of a process, PM sends a request to VFS, and VFS
 * closes the files of the process. PM made the process a zombie and told its
 * parent before VFS replied. Thus wait(2) could return while the files of the
 * child were open. An open(2) of the parent then failed with ENFILE if the
 * child had used the last entries of the file table (POSIX test 8).
 *
 * The child has the only write end of a pipe, and more open files with lower
 * numbers, which VFS closes first. These files have data and no name: at each
 * close VFS waits for the file system, which releases the file. After wait(2),
 * a read from the pipe must give the end of the file. If the child still has
 * the pipe open, the read fails with EAGAIN. The child ends with _exit(2) or
 * with a signal.
 *
 * In half of the rounds the parent first waits for NOTE_EXIT of a kqueue. Then
 * wait(2) with WNOHANG must find the child.
 *
 * Use a node with 4 CPUs (mxh up --cpus 4). With 2 CPUs the servers use the
 * CPU of the parent until VFS has closed the files, and this check passes with
 * the defect.
 */
#include <sys/event.h>
#include <sys/wait.h>

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define ROUNDS		50
#define FILES		40	/* files that the child opens */
#define PIPE_FD		100	/* the write end of the pipe in the child */
#define TIME_LIMIT	120	/* seconds */

/* Wait for the event that the child exited. */
static int
wait_event(int kq)
{
	struct kevent ev;

	return kevent(kq, NULL, 0, &ev, 1, NULL) == 1 &&
	    ev.filter == EVFILT_PROC && (ev.fflags & NOTE_EXIT);
}

static void
child(int fds[2], int use_signal)
{
	static char data[16384];
	char name[] = "wait_files.tmp";
	int fd, i;

	if (dup2(fds[1], PIPE_FD) != PIPE_FD)
		_exit(1);
	close(fds[0]);
	close(fds[1]);
	for (i = 0; i < FILES; i++) {
		fd = open(name, O_RDWR | O_CREAT | O_EXCL, 0600);
		if (fd < 0 || unlink(name) != 0 ||
		    write(fd, data, sizeof(data)) != sizeof(data))
			_exit(1);
	}
	if (use_signal)
		kill(getpid(), SIGKILL);
	_exit(0);
}

int
main(void)
{
	struct kevent ev;
	int fds[2], go[2], kq, i, status, use_signal, use_kqueue;
	int early, ok;
	ssize_t r;
	pid_t pid;
	char c;

	alarm(TIME_LIMIT);
	early = 0;
	if ((kq = kqueue()) < 0) {
		printf("FAIL: kqueue: %s\n", strerror(errno));
		return 1;
	}
	for (i = 0; i < ROUNDS; i++) {
		use_signal = i % 2;
		use_kqueue = i % 4 >= 2;
		if (pipe(fds) != 0 || pipe(go) != 0 ||
		    fcntl(fds[0], F_SETFL, O_NONBLOCK) != 0) {
			printf("FAIL: pipe: %s\n", strerror(errno));
			return 1;
		}
		if ((pid = fork()) < 0) {
			printf("FAIL: fork: %s\n", strerror(errno));
			return 1;
		}
		if (pid == 0) {
			close(go[1]);
			(void)read(go[0], &c, 1);
			close(go[0]);
			child(fds, use_signal);
		}
		close(fds[1]);
		close(go[0]);
		if (use_kqueue) {
			EV_SET(&ev, pid, EVFILT_PROC, EV_ADD, NOTE_EXIT, 0, 0);
			if (kevent(kq, &ev, 1, NULL, 0, NULL) != 0) {
				printf("FAIL: EV_ADD: %s\n", strerror(errno));
				return 1;
			}
		}
		close(go[1]);	/* the child continues */
		if (use_kqueue && !wait_event(kq)) {
			printf("FAIL: no NOTE_EXIT event\n");
			return 1;
		}
		if (waitpid(pid, &status, use_kqueue ? WNOHANG : 0) != pid) {
			printf("FAIL: waitpid does not find the child%s\n",
			    use_kqueue ? " after NOTE_EXIT" : "");
			return 1;
		}
		r = read(fds[0], &c, 1);
		if (r < 0 && errno == EAGAIN)
			early++;
		else if (r != 0) {
			printf("FAIL: read gives %zd: %s\n", r,
			    strerror(errno));
			return 1;
		}
		ok = use_signal ? WIFSIGNALED(status) : status == 0;
		if (!ok) {
			printf("FAIL: the child has the status 0x%x\n",
			    status);
			return 1;
		}
		close(fds[0]);
	}
	if (early != 0) {
		printf("FAIL: the child had open files after wait in %d of %d "
		    "rounds\n", early, ROUNDS);
		return 1;
	}
	printf("PASS: no open files after wait in %d rounds\n", ROUNDS);
	return 0;
}
