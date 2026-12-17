/*
 * Check that a user process cannot use the last free memory. VM keeps a
 * reserve of pages for system processes: when a user process has used all
 * other memory, a server (for example VFS, when it writes the core file of
 * that process) still gets pages for its page faults. Without the reserve,
 * the page fault of the server fails and the server dies.
 *
 * A child maps memory until mmap(2) fails, then reads /proc/meminfo
 * ("pagesize total free largest cached") and sends the text to the parent.
 * After mmap(2) fails, the child must not write to a page that is not
 * present: VM can refuse the page (the free pages above the reserve are
 * fewer than the 1 MB that the last mmap(2) asked for), and the child then
 * gets SIGSEGV. Thus the child opens the file and writes to its buffer
 * before the loop, and makes only system calls after it.
 */
#include <sys/types.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>

#define CHUNK		(1024 * 1024)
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

int
main(void)
{
	long reported = -1;
	int fds[2], status;
	pid_t pid;

	if (pipe(fds) != 0)
		return 1;
	if ((pid = fork()) == 0) {
		struct report r;
		ssize_t len;
		int fd;

		close(fds[0]);
		memset(&r, 0, sizeof(r));
		if ((fd = open("/proc/meminfo", O_RDONLY)) == -1)
			_exit(1);
		while (mmap(NULL, CHUNK, PROT_READ | PROT_WRITE,
		    MAP_ANON | MAP_PRIVATE | MAP_PREALLOC, -1, 0) != MAP_FAILED)
			r.mb++;
		len = read(fd, r.meminfo, sizeof(r.meminfo) - 1);
		if (len <= 0)
			_exit(1);
		write(fds[1], &r, sizeof(r));
		_exit(0);
	}
	close(fds[1]);
	{
		struct report r;

		if (read(fds[0], &r, sizeof(r)) == sizeof(r)) {
			reported = free_pages(r.meminfo);
			printf("      the child mapped %ld MB; %ld pages stay "
			    "free\n", r.mb, reported);
		}
	}
	check("a child maps memory until mmap fails",
	    waitpid(pid, &status, 0) == pid && WIFEXITED(status) &&
	    WEXITSTATUS(status) == 0);
	check("free memory stays for system processes", reported >= MIN_RESERVE);
	check("fork works after the child exits",
	    (pid = fork()) == 0 ? (_exit(0), 0) :
	    pid > 0 && waitpid(pid, &status, 0) == pid);
	return failures ? 1 : 0;
}
