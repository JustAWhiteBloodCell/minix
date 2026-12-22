/*
 * Check that a user process cannot use the last free memory. VM keeps a
 * reserve of pages for system processes: when a user process has used all
 * other memory, a server (for example VFS, when it writes the core file of
 * that process) still gets pages for its page faults. Without the reserve,
 * the page fault of the server fails and the server dies.
 *
 * A child maps memory until mmap(2) fails, first in large parts and then page
 * by page, until no page above the reserve is free. Then it reads
 * /proc/meminfo ("pagesize total free largest cached") and sends the text to
 * the parent.
 *
 * VM can then refuse a new page to the child, and the child gets SIGSEGV if it
 * needs one. This includes the first write to a page that it shares with the
 * parent after fork(2). Thus the child opens the file and writes to its buffer
 * and to errno (which mmap(2) sets when it fails) before the loops, and makes
 * only system calls after them. It makes no core file: a core file of all the
 * memory fills the disk, and the checks after this one then fail.
 *
 * The same applies to the parent while VM has not freed the memory of the
 * child: it makes only system calls until then (wait_memory()).
 */
#include <sys/types.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>

#define CHUNK		(1024 * 1024)
#define PAGE		4096
#define MIN_RESERVE	256	/* pages: the smallest reserve of VM */

static int failures;

static void
check(const char *what, int ok)
{
	printf("%s  %s\n", ok ? "PASS" : "FAIL", what);
	if (!ok)
		failures++;
}

/* What the child sends to the parent. */
struct report {
	long mb;		/* the memory that the child mapped */
	char meminfo[256];	/* the text of /proc/meminfo */
};

/* Return the free pages of a /proc/meminfo text, or -1. */
static long
free_pages(const char *text)
{
	unsigned long pagesize, total, free;

	if (sscanf(text, "%lu %lu %lu", &pagesize, &total, &free) != 3)
		return -1;
	return (long)free;
}

/*
 * Wait until VM has the memory of a child that exited. PM ends waitpid(2)
 * before VM frees the memory of the child. After that, PM gives up the process
 * ID, and kill(2) fails.
 */
static void
wait_memory(pid_t pid)
{
	while (kill(pid, 0) == 0)
		usleep(1000);
}

int
main(void)
{
	long reported = -1;
	struct report report;
	int fds[2], ok, status;
	pid_t pid;

	if (pipe(fds) != 0)
		return 1;
	/* The dynamic linker writes to memory at the first call of a function:
	 * make the first calls of wait_memory() before the fork. */
	kill(getpid(), 0);
	usleep(1);
	if ((pid = fork()) == 0) {
		const struct rlimit no_core = { 0, 0 };
		struct report r;
		ssize_t len;
		int fd;

		close(fds[0]);
		memset(&r, 0, sizeof(r));
		errno = 0;
		setrlimit(RLIMIT_CORE, &no_core);
		if ((fd = open("/proc/meminfo", O_RDONLY)) == -1)
			_exit(1);
		while (mmap(NULL, CHUNK, PROT_READ | PROT_WRITE,
		    MAP_ANON | MAP_PRIVATE | MAP_PREALLOC, -1, 0) != MAP_FAILED)
			r.mb++;
		while (mmap(NULL, PAGE, PROT_READ | PROT_WRITE,
		    MAP_ANON | MAP_PRIVATE | MAP_PREALLOC, -1, 0) != MAP_FAILED)
			;
		len = read(fd, r.meminfo, sizeof(r.meminfo) - 1);
		if (len <= 0)
			_exit(1);
		write(fds[1], &r, sizeof(r));
		_exit(0);
	}
	errno = 0;
	close(fds[1]);
	ok = waitpid(pid, &status, 0) == pid && WIFEXITED(status) &&
	    WEXITSTATUS(status) == 0;
	wait_memory(pid);
	if (read(fds[0], &report, sizeof(report)) == sizeof(report)) {
		reported = free_pages(report.meminfo);
		printf("      the child mapped %ld MB; %ld pages stay free\n",
		    report.mb, reported);
	}
	check("a child maps memory until mmap fails", ok);
	check("free memory stays for system processes", reported >= MIN_RESERVE);
	check("fork works after the child exits",
	    (pid = fork()) == 0 ? (_exit(0), 0) :
	    pid > 0 && waitpid(pid, &status, 0) == pid);
	return failures ? 1 : 0;
}
