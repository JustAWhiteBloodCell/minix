/*
 * eventfd: event counters with a file descriptor (eventfd(2), the eventfd
 * driver, /dev/eventfd).
 *
 * It checks the counter (a write adds, a read gives the sum and clears
 * it), the semaphore mode, EAGAIN with EFD_NONBLOCK on an empty or full
 * counter, EINVAL for a short buffer and for 0xffffffffffffffff, a read
 * that waits until a different process writes, a read that a signal
 * interrupts, select(2), EFD_CLOEXEC, and that the counter of a closed
 * descriptor is free again.
 *
 * Root cause that it shows if it fails: MINIX-CS had no eventfd(2), so
 * programs that need it (curl, glib) could not run.
 *
 * It writes a FAIL: line for each failure and exits with status 1 if a
 * check fails.
 */
#include <sys/types.h>
#include <sys/eventfd.h>
#include <sys/select.h>
#include <sys/wait.h>

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static int fail;

#define CHECK(cond, ...) do {						\
	if (!(cond)) {							\
		printf("FAIL: " __VA_ARGS__);				\
		printf(" (errno %d)\n", errno);				\
		fail = 1;						\
	}								\
} while (0)

static void
on_alarm(int sig)
{
	(void)sig;
}

int
main(void)
{
	struct sigaction sa;
	struct timeval tv;
	eventfd_t v;
	uint64_t big;
	fd_set rd, wr;
	char small[4];
	int fd, fd2, i, status;
	pid_t pid;

	alarm(30);
	fd = eventfd(5, 0);
	CHECK(fd >= 0, "eventfd");
	CHECK(fcntl(fd, F_GETFD) == 0, "no FD_CLOEXEC without EFD_CLOEXEC");
	CHECK(eventfd_write(fd, 3) == 0 && eventfd_write(fd, 2) == 0,
	    "eventfd_write");
	CHECK(eventfd_read(fd, &v) == 0 && v == 10, "read gives %ju",
	    (uintmax_t)v);
	CHECK(read(fd, small, sizeof(small)) == -1 && errno == EINVAL,
	    "read of 4 bytes");
	big = UINT64_MAX;
	CHECK(write(fd, &big, sizeof(big)) == -1 && errno == EINVAL,
	    "write of 0xffffffffffffffff");

	/* A read waits until a different process writes. */
	if ((pid = fork()) == 0) {
		usleep(200000);
		_exit(eventfd_write(fd, 7) == 0 ? 0 : 1);
	}
	CHECK(eventfd_read(fd, &v) == 0 && v == 7, "read after a wait: %ju",
	    (uintmax_t)v);
	waitpid(pid, &status, 0);

	/* A signal interrupts a read that waits. */
	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = on_alarm;
	sigaction(SIGALRM, &sa, NULL);
	alarm(1);
	CHECK(eventfd_read(fd, &v) == -1 && errno == EINTR,
	    "a signal interrupts the read");
	alarm(30);

	/* select(2) */
	FD_ZERO(&rd);
	FD_ZERO(&wr);
	FD_SET(fd, &rd);
	FD_SET(fd, &wr);
	tv.tv_sec = 0;
	tv.tv_usec = 0;
	CHECK(select(fd + 1, &rd, &wr, NULL, &tv) == 1 && !FD_ISSET(fd, &rd) &&
	    FD_ISSET(fd, &wr), "select of an empty counter");
	if ((pid = fork()) == 0) {
		usleep(200000);
		_exit(eventfd_write(fd, 1) == 0 ? 0 : 1);
	}
	FD_ZERO(&rd);
	FD_SET(fd, &rd);
	tv.tv_sec = 5;
	CHECK(select(fd + 1, &rd, NULL, NULL, &tv) == 1 && FD_ISSET(fd, &rd),
	    "select waits for a write");
	waitpid(pid, &status, 0);
	CHECK(eventfd_read(fd, &v) == 0 && v == 1, "read after select");
	close(fd);

	/* The semaphore mode and EFD_NONBLOCK. */
	fd = eventfd(2, EFD_SEMAPHORE | EFD_NONBLOCK | EFD_CLOEXEC);
	CHECK(fd >= 0 && fcntl(fd, F_GETFD) == FD_CLOEXEC &&
	    (fcntl(fd, F_GETFL) & O_NONBLOCK), "EFD_NONBLOCK, EFD_CLOEXEC");
	CHECK(eventfd_read(fd, &v) == 0 && v == 1 && eventfd_read(fd, &v) == 0 &&
	    v == 1, "semaphore reads");
	CHECK(eventfd_read(fd, &v) == -1 && errno == EAGAIN,
	    "EAGAIN on an empty counter");
	big = UINT64_MAX - 1;
	CHECK(write(fd, &big, sizeof(big)) == 8, "write of the largest value");
	CHECK(eventfd_write(fd, 1) == -1 && errno == EAGAIN,
	    "EAGAIN on a full counter");
	close(fd);

	CHECK(eventfd(0, 0x40000000) == -1 && errno == EINVAL, "bad flags");

	/* The counters of closed descriptors are free again. */
	for (i = 0; i < 2000; i++) {
		if ((fd2 = eventfd(0, 0)) < 0)
			break;
		close(fd2);
	}
	CHECK(i == 2000, "eventfd %d after closes", i);

	printf("eventfd: %s\n", fail ? "FAIL" : "PASS");
	return fail;
}
