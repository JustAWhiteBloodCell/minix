/*
 * misc: small calls of a FreeBSD program (docs/freebsd-compat.md, step 1).
 * It checks getcwd(3) after chdir(2), isatty(3) and tcgetattr(3) on a file
 * that is not a terminal, sysctl(3) names (kern.ostype, hw.pagesize,
 * hw.ncpu, kern.osreldate), arc4random_buf(3) (getrandom(2)),
 * clock_gettime(2) and nanosleep(2), poll(2) on a pipe, getrlimit(2), and
 * mmap(2) with MAP_ALIGNED.
 *
 * Root cause that it shows if it fails: the tables and translations of
 * the shim (minix/compat/fbsdshim).
 *
 * It writes a FAIL: line for each failure and exits with status 1 if a
 * check fails.
 */
#include <sys/types.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/sysctl.h>

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

static int fail;

#define CHECK(cond, ...) do {						\
	if (!(cond)) {							\
		printf("FAIL: " __VA_ARGS__);				\
		printf("\n");						\
		fail = 1;						\
	}								\
} while (0)

int
main(int argc, char **argv)
{
	char buf[256], rnd[64];
	struct termios t;
	struct timespec a, b, d = { 0, 50000000 };
	struct pollfd pfd;
	struct rlimit rl;
	size_t len;
	int fds[2], v, i, nz, fd;
	void *p;

	(void) argc;
	CHECK(chdir("/usr/bin") == 0, "chdir");
	CHECK(getcwd(buf, sizeof(buf)) != NULL && strcmp(buf, "/usr/bin") == 0,
	    "getcwd: %s (errno %d)", buf, errno);
	chdir("/tmp");

	fd = open("/tmp", O_RDONLY | O_DIRECTORY);
	CHECK(fd >= 0, "open O_DIRECTORY");
	CHECK(!isatty(fd) && errno == ENOTTY, "isatty of a directory: errno %d",
	    errno);
	CHECK(tcgetattr(fd, &t) != 0, "tcgetattr of a directory");
	close(fd);

	len = sizeof(buf);
	CHECK(sysctlbyname("kern.ostype", buf, &len, NULL, 0) == 0 &&
	    strcmp(buf, "FreeBSD") == 0, "kern.ostype");
	len = sizeof(v);
	CHECK(sysctlbyname("hw.pagesize", &v, &len, NULL, 0) == 0 && v == 4096,
	    "hw.pagesize %d", v);
	len = sizeof(v);
	CHECK(sysctlbyname("hw.ncpu", &v, &len, NULL, 0) == 0 && v >= 1,
	    "hw.ncpu %d", v);
	CHECK(sysconf(_SC_NPROCESSORS_ONLN) >= 1, "_SC_NPROCESSORS_ONLN");
	len = sizeof(v);
	CHECK(sysctlbyname("kern.osreldate", &v, &len, NULL, 0) == 0 &&
	    v >= 1500000, "kern.osreldate %d", v);
	len = sizeof(buf);
	CHECK(sysctlbyname("no.such.name", buf, &len, NULL, 0) != 0 &&
	    errno == ENOENT, "unknown name: errno %d", errno);

	memset(rnd, 0, sizeof(rnd));
	arc4random_buf(rnd, sizeof(rnd));
	for (i = nz = 0; i < (int) sizeof(rnd); i++)
		nz += rnd[i] != 0;
	CHECK(nz > 32, "arc4random_buf: %d bytes not 0", nz);

	CHECK(clock_gettime(CLOCK_MONOTONIC, &a) == 0, "clock_gettime");
	CHECK(nanosleep(&d, NULL) == 0, "nanosleep");
	clock_gettime(CLOCK_MONOTONIC, &b);
	v = (int) ((b.tv_sec - a.tv_sec) * 1000 + (b.tv_nsec - a.tv_nsec) /
	    1000000);
	CHECK(v >= 40 && v < 2000, "nanosleep of 50 ms took %d ms", v);

	CHECK(pipe(fds) == 0, "pipe");
	pfd.fd = fds[0];
	pfd.events = POLLIN;
	CHECK(poll(&pfd, 1, 0) == 0, "poll of an empty pipe");
	write(fds[1], "x", 1);
	CHECK(poll(&pfd, 1, 1000) == 1 && (pfd.revents & POLLIN),
	    "poll of a pipe with data: revents 0x%x", pfd.revents);
	close(fds[0]);
	close(fds[1]);

	CHECK(getrlimit(RLIMIT_NOFILE, &rl) == 0 && rl.rlim_cur > 0,
	    "getrlimit RLIMIT_NOFILE");

	p = mmap(NULL, 3 * 4096, PROT_READ | PROT_WRITE,
	    MAP_ANON | MAP_PRIVATE | MAP_ALIGNED(20), -1, 0);
	CHECK(p != MAP_FAILED && ((uintptr_t) p & 0xfffff) == 0,
	    "mmap MAP_ALIGNED(20): %p", p);
	if (p != MAP_FAILED) {
		memset(p, 1, 3 * 4096);
		CHECK(munmap(p, 3 * 4096) == 0, "munmap");
	}

	printf("%s: %s\n", argv[0], fail ? "FAIL" : "PASS");
	return fail;
}
