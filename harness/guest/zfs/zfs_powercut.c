/*
 * The writes of a power-cut check of ZFS (docs/zfs.md, step 6).
 *
 * "zfs_powercut write DIR SECONDS" writes files DIR/f.N until the time
 * limit or a power cut. After fsync(2) of a file, it adds the line "N" to
 * DIR/log and does fsync(2) of the log. A second process at the same time
 * writes, renames and removes files in DIR/tmp without fsync(2), so that
 * the pool has transactions that are not complete at the power cut.
 *
 * "zfs_powercut check DIR" runs after the next start. Each file of the
 * log must be complete: ZFS must not lose data after fsync(2) returns. The
 * last line of the log can be incomplete; the check ignores it.
 */

#include <sys/stat.h>
#include <sys/wait.h>

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define MAXSIZE (256 * 1024)

static unsigned char buf[MAXSIZE], rbuf[MAXSIZE];

/* The size and the contents of file N come from N only. */
static size_t
fill(unsigned long n)
{
	unsigned long x = n * 2654435761UL + 1;
	size_t size, i;

	size = 1 + (n * 7919) % MAXSIZE;
	for (i = 0; i < size; i++) {
		x = x * 6364136223846793005UL + 1442695040888963407UL;
		buf[i] = (unsigned char)(x >> 56);
	}
	return size;
}

static void
xwrite(int fd, const void *p, size_t len, const char *what)
{
	if (write(fd, p, len) != (ssize_t)len) {
		printf("FAIL: write %s: %s\n", what, strerror(errno));
		exit(1);
	}
}

static void
churn(const char *dir)
{
	char a[1024], b[1024];
	unsigned long n;
	int fd;

	snprintf(a, sizeof(a), "%s/tmp", dir);
	(void)mkdir(a, 0755);
	for (n = 0;; n++) {
		snprintf(a, sizeof(a), "%s/tmp/a.%lu", dir, n % 64);
		snprintf(b, sizeof(b), "%s/tmp/b.%lu", dir, n % 64);
		if ((fd = open(a, O_WRONLY | O_CREAT | O_TRUNC, 0644)) < 0)
			continue;
		xwrite(fd, buf, 1 + (n * 4093) % MAXSIZE, a);
		close(fd);
		(void)rename(a, b);
		if (n % 3 == 0)
			(void)unlink(b);
	}
}

static int
do_write(const char *dir, int seconds)
{
	char name[1024], line[32];
	unsigned long n;
	pid_t pid;
	size_t size;
	int fd, log;

	snprintf(name, sizeof(name), "%s/log", dir);
	if ((log = open(name, O_WRONLY | O_CREAT | O_APPEND, 0644)) < 0) {
		printf("FAIL: open %s: %s\n", name, strerror(errno));
		return 1;
	}
	(void)fill(0);
	if ((pid = fork()) == 0) {
		alarm(seconds);
		churn(dir);
		_exit(0);
	}
	alarm(seconds);
	for (n = 1;; n++) {
		size = fill(n);
		snprintf(name, sizeof(name), "%s/f.%lu", dir, n);
		if ((fd = open(name, O_WRONLY | O_CREAT | O_TRUNC, 0644)) < 0) {
			printf("FAIL: open %s: %s\n", name, strerror(errno));
			break;
		}
		xwrite(fd, buf, size, name);
		if (fsync(fd) != 0) {
			printf("FAIL: fsync %s: %s\n", name, strerror(errno));
			break;
		}
		close(fd);
		snprintf(line, sizeof(line), "%lu\n", n);
		xwrite(log, line, strlen(line), "log");
		if (fsync(log) != 0) {
			printf("FAIL: fsync of the log: %s\n", strerror(errno));
			break;
		}
	}
	kill(pid, SIGKILL);
	return 1;
}

static int
do_check(const char *dir)
{
	char name[1024], line[32];
	unsigned long n, files = 0;
	size_t size, len;
	FILE *log;
	int fd, failures = 0;
	ssize_t got;

	snprintf(name, sizeof(name), "%s/log", dir);
	if ((log = fopen(name, "r")) == NULL) {
		printf("FAIL: open %s: %s\n", name, strerror(errno));
		return 1;
	}
	while (fgets(line, sizeof(line), log) != NULL) {
		len = strlen(line);
		if (len == 0 || line[len - 1] != '\n')
			break;
		n = strtoul(line, NULL, 10);
		size = fill(n);
		files++;
		snprintf(name, sizeof(name), "%s/f.%lu", dir, n);
		if ((fd = open(name, O_RDONLY)) < 0) {
			printf("FAIL: %s is in the log but is missing: %s\n",
			    name, strerror(errno));
			failures++;
			continue;
		}
		got = read(fd, rbuf, sizeof(rbuf));
		close(fd);
		if (got != (ssize_t)size || memcmp(buf, rbuf, size) != 0) {
			printf("FAIL: %s has %zd bytes, not the %zu bytes "
			    "that fsync wrote\n", name, got, size);
			failures++;
		}
	}
	fclose(log);
	printf("%lu files after fsync, %d damaged or missing\n", files,
	    failures);
	if (files == 0) {
		printf("FAIL: the log has no file\n");
		failures++;
	}
	return failures != 0;
}

int
main(int argc, char **argv)
{
	if (argc == 4 && strcmp(argv[1], "write") == 0)
		return do_write(argv[2], atoi(argv[3]));
	if (argc == 3 && strcmp(argv[1], "check") == 0)
		return do_check(argv[2]);
	fprintf(stderr, "usage: zfs_powercut write DIR SECONDS | check DIR\n");
	return 2;
}
