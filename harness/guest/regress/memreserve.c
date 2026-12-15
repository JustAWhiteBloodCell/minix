/*
 * Check that a user process cannot use the last free memory. VM keeps a
 * reserve of pages for system processes: when a user process has used all
 * other memory, a server (for example VFS, when it writes the core file of
 * that process) still gets pages for its page faults. Without the reserve,
 * the page fault of the server fails and the server dies.
 *
 * A child maps memory until mmap(2) fails, then reports the number of free
 * pages from /proc/meminfo ("pagesize total free largest cached").
 */
#include <sys/mman.h>
#include <sys/wait.h>
#include <stdio.h>
#include <stdlib.h>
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

static long
free_pages(void)
{
	unsigned long pagesize, total, free;
	FILE *fp;
	int n;

	if ((fp = fopen("/proc/meminfo", "r")) == NULL)
		return -1;
	n = fscanf(fp, "%lu %lu %lu", &pagesize, &total, &free);
	fclose(fp);
	return n == 3 ? (long)free : -1;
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
		long n = 0, pages;

		close(fds[0]);
		while (mmap(NULL, CHUNK, PROT_READ | PROT_WRITE,
		    MAP_ANON | MAP_PRIVATE | MAP_PREALLOC, -1, 0) != MAP_FAILED)
			n++;
		pages = free_pages();
		printf("      the child mapped %ld MB; %ld pages stay free\n",
		    n, pages);
		write(fds[1], &pages, sizeof(pages));
		_exit(0);
	}
	close(fds[1]);
	if (read(fds[0], &reported, sizeof(reported)) != sizeof(reported))
		reported = -1;
	check("a child maps memory until mmap fails",
	    waitpid(pid, &status, 0) == pid && WIFEXITED(status) &&
	    WEXITSTATUS(status) == 0);
	check("free memory stays for system processes", reported >= MIN_RESERVE);
	check("fork works after the child exits",
	    (pid = fork()) == 0 ? (_exit(0), 0) :
	    pid > 0 && waitpid(pid, &status, 0) == pid);
	return failures ? 1 : 0;
}
