/*
 * The checks of the character devices of the FreeBSD driver shim
 * (docs/device-model.md, L4) with the test driver cdev_drv.c on
 * /dev/fbtest:
 *   - each open has its own private data (devfs_set_cdevpriv()), and the
 *     destructor runs at the close of the open;
 *   - d_close runs at the last close of the device only;
 *   - write(2) and read(2) through uiomove(9), also with 8 KB (more than
 *     one page);
 *   - ioctl(2) with data in, data out, and copyout(9) to an address in
 *     the data (the user process);
 *   - copyinstr(9) reads a string of the user process: also a string that
 *     ends at the end of the last page, one in two pages, and one that is too
 *     long. A copyinstr() that uses the address in the driver itself stops
 *     the driver with SIGSEGV;
 *   - a read that does not wait (O_NONBLOCK) gives EAGAIN;
 *   - select(2) waits until another process writes;
 *   - a signal interrupts a read that waits (VFS cancels the request, and
 *     the sleep of the driver ends with EINTR); the driver works after it.
 * The program writes a "FAIL:" line for each failure and exits with 1 if
 * a check fails.
 */
#include <sys/ioctl.h>
#include <lwp.h>
#include <sys/lwpctl.h>
#include <sys/mman.h>
#include <sys/sysctl.h>
#include <sys/select.h>
#include <sys/wait.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <minix/ipc.h>

#include "cdev_test.h"

#define DEV	"/dev/fbtest"

static int failures;

#define FAIL(...) do {							\
	printf("FAIL: " __VA_ARGS__);					\
	printf("\n");							\
	failures++;							\
} while (0)

static void
on_alarm(int sig)
{
}

static int
dev_open(int flags)
{
	int fd;

	if ((fd = open(DEV, flags)) < 0) {
		printf("FAIL: open %s: %s\n", DEV, strerror(errno));
		exit(1);
	}
	return fd;
}

static void
get_stats(int fd, struct fbt_stats *st)
{

	memset(st, 0, sizeof(*st));
	if (ioctl(fd, FBT_STATS, st) != 0)
		FAIL("FBT_STATS: %s", strerror(errno));
}

static void
check_private(int fd1, int fd2)
{
	int id1 = 0, id2 = 0;

	if (ioctl(fd1, FBT_GETID, &id1) != 0 ||
	    ioctl(fd2, FBT_GETID, &id2) != 0)
		FAIL("FBT_GETID: %s", strerror(errno));
	else if (id1 == 0 || id1 == id2)
		FAIL("the opens have the IDs %d and %d", id1, id2);
}

static void
check_rw(int fd1, int fd2)
{
	static char big[FBT_FIFO], back[FBT_FIFO];
	char buf[16];
	ssize_t n;
	size_t i;

	if ((n = write(fd1, "abc", 3)) != 3)
		FAIL("write gives %zd: %s", n, strerror(errno));
	memset(buf, 0, sizeof(buf));
	if ((n = read(fd2, buf, sizeof(buf))) != 3 || memcmp(buf, "abc", 3))
		FAIL("read gives %zd (%.3s)", n, buf);

	for (i = 0; i < sizeof(big); i++)
		big[i] = (char)(i * 7 + i / 251);
	if ((n = write(fd1, big, sizeof(big))) != (ssize_t)sizeof(big))
		FAIL("write of %zu bytes gives %zd", sizeof(big), n);
	if ((n = read(fd1, back, sizeof(back))) != (ssize_t)sizeof(back))
		FAIL("read of %zu bytes gives %zd", sizeof(back), n);
	else if (memcmp(big, back, sizeof(big)) != 0)
		FAIL("read of %zu bytes gives other data", sizeof(back));
}

static void
check_ioctl(int fd)
{
	char text[64];
	struct fbt_ptr ptr;
	int v = 5;

	if (ioctl(fd, FBT_ADD, &v) != 0 || v != 1005)
		FAIL("FBT_ADD gives %d: %s", v, strerror(errno));
	memset(text, 0, sizeof(text));
	ptr.buf = text;
	ptr.len = sizeof(text);
	if (ioctl(fd, FBT_PTR, &ptr) != 0)
		FAIL("FBT_PTR: %s", strerror(errno));
	else if (strcmp(text, FBT_PTR_TEXT) != 0)
		FAIL("FBT_PTR gives \"%s\"", text);
	if (ioctl(fd, _IO('f', 99)) != -1 || errno != ENOTTY)
		FAIL("an unknown ioctl does not give ENOTTY: %s",
		    strerror(errno));
}

static void
check_str(int fd, const char *what, const char *addr, size_t max, int error,
    size_t done)
{
	struct fbt_str s;

	memset(&s, 0, sizeof(s));
	s.str = addr;
	s.max = max;
	if (ioctl(fd, FBT_STR, &s) != 0) {
		FAIL("FBT_STR, %s: %s", what, strerror(errno));
		return;
	}
	if (s.error != error)
		FAIL("copyinstr, %s: error %d, not %d", what, s.error, error);
	if (error == EFAULT)
		return;
	if (s.done != done)
		FAIL("copyinstr, %s: length %zu, not %zu", what, s.done, done);
	if (error == 0 && strncmp(s.text, addr, sizeof(s.text) - 1) != 0)
		FAIL("copyinstr, %s: gives \"%s\"", what, s.text);
}

static void
check_copyinstr(int fd)
{
	size_t page = sysconf(_SC_PAGESIZE);
	char *p;

	p = mmap(NULL, 3 * page, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE,
	    -1, 0);
	if (p == MAP_FAILED) {
		FAIL("mmap: %s", strerror(errno));
		return;
	}
	memset(p, 'x', 2 * page);
	if (munmap(p + 2 * page, page) != 0)
		FAIL("munmap: %s", strerror(errno));

	strcpy(p, "hello");
	check_str(fd, "a short string", p, 1024, 0, 6);
	check_str(fd, "a string that fits exactly", p, 6, 0, 6);
	check_str(fd, "a string that is too long", p, 5, ENAMETOOLONG, 5);
	strcpy(p + page - 3, "two pages");
	check_str(fd, "a string in two pages", p + page - 3, 1024, 0, 10);
	strcpy(p + 2 * page - 5, "last");
	check_str(fd, "a string at the end of the memory", p + 2 * page - 5,
	    1024, 0, 5);
	p[2 * page - 1] = 'x';
	check_str(fd, "a string without an end", p + 2 * page - 5, 1024,
	    EFAULT, 0);
	munmap(p, 2 * page);
}

/*
 * With the receive pool of the kernel, a worker of the pool receives an
 * ioctl and runs it ("cdevpool"): the request goes to no other thread.
 * Without the pool, the leader receives each request and gives it to a
 * worker ("cdev"), which wakes the worker and then the leader again.
 */
static void
check_pool(int fd)
{
	struct fbt_thread t;
	int i, pool = 0;

	if (_minix_ipcvecs.pool_receive == NULL) {
		printf("the kernel has no receive pool\n");
		return;
	}
	for (i = 0; i < 20; i++) {
		memset(&t, 0, sizeof(t));
		if (ioctl(fd, FBT_THREAD, &t) != 0) {
			FAIL("FBT_THREAD: %s", strerror(errno));
			return;
		}
		if (strncmp(t.name, "cdevpool", 8) == 0)
			pool++;
	}
	if (pool < 20)
		FAIL("%d of 20 ioctls ran in a worker of the receive pool "
		    "(the last in \"%s\")", pool, t.name);
}

#define CPU_CLIENTS	4
#define CPU_ROUNDS	500

/*
 * A worker of the receive pool of the driver on the CPU of the client runs
 * the ioctl: VFS sends the request with the slot of the client (AMF_FOR),
 * and the kernel gives it to the pool thread on the home CPU of the client.
 * Without the hint, the kernel takes the thread on the CPU of VFS, so the
 * work of all clients runs on one CPU. The clients compare the CPU where
 * they run between ioctls with the CPU of the thread of the driver.
 */
static void
check_cpu(int fd)
{
	struct lwpctl *lc;
	struct fbt_thread t;
	int fds[2], i, j, n, same, all, status, ncpu;
	size_t len = sizeof(ncpu);
	int res[2];

	if (_minix_ipcvecs.pool_receive == NULL)
		return;
	if (sysctlbyname("hw.ncpu", &ncpu, &len, NULL, 0) != 0 || ncpu < 2) {
		printf("one CPU: no check of the CPU of the pool thread\n");
		return;
	}
	if (pipe(fds) != 0) {
		FAIL("pipe: %s", strerror(errno));
		return;
	}
	for (i = 0; i < CPU_CLIENTS; i++) {
		if (fork() != 0)
			continue;
		close(fds[0]);
		res[0] = res[1] = 0;
		if (_lwp_ctl(LWPCTL_FEATURE_CURCPU, &lc) != 0)
			_exit(1);
		for (j = 0; j < CPU_ROUNDS; j++) {
			int c;

			/* Run on the home CPU: the client goes back there
			 * after the reply, when it uses the CPU.
			 */
			for (n = 0; n < 20000; n++)
				__asm volatile("" ::: "memory");
			c = (int)lc->lc_curcpu;
			if (ioctl(fd, FBT_THREAD, &t) != 0)
				_exit(1);
			res[1]++;
			if (t.cpu == c)
				res[0]++;
		}
		write(fds[1], res, sizeof(res));
		_exit(0);
	}
	close(fds[1]);
	same = all = 0;
	while (read(fds[0], res, sizeof(res)) == sizeof(res)) {
		same += res[0];
		all += res[1];
	}
	close(fds[0]);
	for (i = 0; i < CPU_CLIENTS; i++)
		if (wait(&status) < 0 || !WIFEXITED(status) ||
		    WEXITSTATUS(status) != 0)
			FAIL("a client of the CPU check failed");
	printf("%d of %d ioctls ran on the CPU of the client\n", same, all);
	if (all == 0 || same * 10 < all * 8)
		FAIL("%d of %d ioctls ran on the CPU of the client (at least "
		    "80 %%)", same, all);
}

static void
check_nonblock(int fd)
{
	char c;
	int fl = fcntl(fd, F_GETFL);

	fcntl(fd, F_SETFL, fl | O_NONBLOCK);
	if (read(fd, &c, 1) != -1 || errno != EAGAIN)
		FAIL("a read without data and O_NONBLOCK does not give "
		    "EAGAIN: %s", strerror(errno));
	fcntl(fd, F_SETFL, fl);
}

static void
check_select(int fd)
{
	struct timeval tv = { 10, 0 };
	fd_set rfds;
	pid_t pid;
	char c = 0;
	int r, wfd, status;

	FD_ZERO(&rfds);
	FD_SET(fd, &rfds);
	tv.tv_sec = 0;
	if ((r = select(fd + 1, &rfds, NULL, NULL, &tv)) != 0)
		FAIL("select without data gives %d", r);

	if ((pid = fork()) == 0) {
		sleep(1);
		wfd = dev_open(O_WRONLY);
		_exit(write(wfd, "s", 1) == 1 ? 0 : 1);
	}
	FD_ZERO(&rfds);
	FD_SET(fd, &rfds);
	tv.tv_sec = 10;
	if ((r = select(fd + 1, &rfds, NULL, NULL, &tv)) != 1 ||
	    !FD_ISSET(fd, &rfds))
		FAIL("select does not end at the write: %d", r);
	else if (read(fd, &c, 1) != 1 || c != 's')
		FAIL("read after select gives '%c'", c);
	waitpid(pid, &status, 0);
	if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
		FAIL("the writer failed (status 0x%x)", status);
}

static void
check_interrupt(int fd)
{
	struct sigaction sa;
	struct fbt_stats st;
	char c;
	ssize_t n;

	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = on_alarm;
	sigaction(SIGALRM, &sa, NULL);	/* no SA_RESTART */
	alarm(1);
	n = read(fd, &c, 1);
	alarm(0);
	if (n != -1 || errno != EINTR)
		FAIL("a read that waits gives %zd (%s) at a signal", n,
		    strerror(errno));
	/* The worker of the read must end its sleep. */
	sleep(1);
	get_stats(fd, &st);
	if (st.interrupted != 1)
		FAIL("the driver has %d interrupted reads, not 1",
		    st.interrupted);
	if (write(fd, "i", 1) != 1 || read(fd, &c, 1) != 1 || c != 'i')
		FAIL("the device does not work after the interrupt");
}

int
main(void)
{
	struct fbt_stats st;
	int fd1, fd2, fd3;

	signal(SIGALRM, on_alarm);
	fd1 = dev_open(O_RDWR);
	fd2 = dev_open(O_RDWR);
	check_private(fd1, fd2);
	check_rw(fd1, fd2);
	check_copyinstr(fd1);
	check_ioctl(fd1);
	check_pool(fd1);
	check_cpu(fd1);
	check_nonblock(fd1);
	check_select(fd1);
	check_interrupt(fd1);

	/* The writer of check_select() closed its open. */
	close(fd2);
	get_stats(fd1, &st);
	if (st.dtors != 2 || st.d_closes != 0)
		FAIL("after the first close: %d destructors, %d d_close",
		    st.dtors, st.d_closes);
	close(fd1);
	fd3 = dev_open(O_RDONLY);
	get_stats(fd3, &st);
	/* Opens: fd1, fd2, the writer of check_select(), fd3. The close of
	 * fd1 was the last close.
	 */
	if (st.d_opens != 4 || st.dtors != 3 || st.d_closes != 1)
		FAIL("after the last close: %d d_open, %d destructors, "
		    "%d d_close (expected 4, 3, 1)", st.d_opens, st.dtors,
		    st.d_closes);
	close(fd3);

	if (failures == 0)
		printf("ok: the character device works\n");
	return failures != 0;
}
