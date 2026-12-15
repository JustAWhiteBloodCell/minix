/*
 * Check mprotect(2) and the protection of mmap(2). VM keeps the protection
 * of each region: PROT_NONE gives no access, PROT_READ gives no write. A
 * change of a part of a region splits the region. The kernel also obeys
 * the protection when it copies data for a system call.
 */
#include <sys/mman.h>
#include <sys/wait.h>

#include <errno.h>
#include <fcntl.h>
#include <setjmp.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static int failures;
static sigjmp_buf env;
static size_t pg;

static void check(const char *title, int ok)
{
	printf("%s  %s\n", ok ? "PASS" : "FAIL", title);
	if (!ok)
		failures++;
}

static void on_segv(int sig)
{
	siglongjmp(env, 1);
}

/* Return 1 if a read of 'p' is possible. */
static int can_read(volatile char *p)
{
	volatile char c;

	if (sigsetjmp(env, 1))
		return 0;
	c = *p;
	(void)c;
	return 1;
}

/* Return 1 if a write to 'p' is possible. The write keeps the value. */
static int can_write(volatile char *p)
{
	if (sigsetjmp(env, 1))
		return 0;
	*p = *p;
	return 1;
}

int
main(void)
{
	struct sigaction sa;
	char *p, *q;
	int fd[2], status;
	pid_t pid;

	pg = (size_t)sysconf(_SC_PAGESIZE);
	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = on_segv;
	sigaction(SIGSEGV, &sa, NULL);

	p = mmap(NULL, pg, PROT_NONE, MAP_ANON | MAP_PRIVATE, -1, 0);
	check("mmap with PROT_NONE gives no read access",
	    p != MAP_FAILED && !can_read(p));
	check("mmap with PROT_NONE gives no write access", !can_write(p));
	munmap(p, pg);

	p = mmap(NULL, pg, PROT_READ, MAP_ANON | MAP_PRIVATE, -1, 0);
	check("mmap with PROT_READ gives read and no write",
	    can_read(p) && !can_write(p));
	munmap(p, pg);

	/* VM allocates the pages of MAP_PREALLOC at once, also for a region
	 * that is not writable.
	 */
	p = mmap(NULL, 2 * pg, PROT_READ, MAP_ANON | MAP_PRIVATE | MAP_PREALLOC,
	    -1, 0);
	check("mmap with PROT_READ and MAP_PREALLOC",
	    p != MAP_FAILED && can_read(p) && p[pg] == 0 && !can_write(p));
	munmap(p, 2 * pg);
	p = mmap(NULL, pg, PROT_NONE, MAP_ANON | MAP_PRIVATE | MAP_PREALLOC,
	    -1, 0);
	check("mmap with PROT_NONE and MAP_PREALLOC",
	    p != MAP_FAILED && !can_read(p) &&
	    mprotect(p, pg, PROT_READ) == 0 && can_read(p));
	munmap(p, pg);

	p = mmap(NULL, 4 * pg, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE,
	    -1, 0);
	memset(p, 'x', 4 * pg);
	check("mprotect of one page in a region",
	    mprotect(p + pg, pg, PROT_NONE) == 0);
	check("the page has no access",
	    !can_read(p + pg) && !can_write(p + pg));
	check("the other pages of the region keep their access",
	    can_write(p) && can_write(p + 2 * pg) && can_write(p + 3 * pg));
	check("mprotect gives read-only access",
	    mprotect(p + 2 * pg, pg, PROT_READ) == 0 && can_read(p + 2 * pg) &&
	    !can_write(p + 2 * pg));

	/* The kernel copies with the protection of the process. */
	pipe(fd);
	write(fd[1], "abc", 3);
	errno = 0;
	check("read(2) into a read-only page fails with EFAULT",
	    read(fd[0], p + 2 * pg, 3) == -1 && errno == EFAULT);
	errno = 0;
	check("write(2) from a page without access fails with EFAULT",
	    write(fd[1], p + pg, 3) == -1 && errno == EFAULT);
	close(fd[0]);
	close(fd[1]);

	/* A child gets the protection of its parent. */
	if ((pid = fork()) == 0)
		_exit(!can_read(p + pg) && can_write(p) &&
		    !can_write(p + 2 * pg) ? 0 : 1);
	waitpid(pid, &status, 0);
	check("fork(2) copies the protection",
	    WIFEXITED(status) && WEXITSTATUS(status) == 0);

	check("mprotect gives access again; the data stays",
	    mprotect(p, 4 * pg, PROT_READ | PROT_WRITE) == 0 &&
	    p[pg] == 'x' && p[2 * pg] == 'x' && can_write(p + pg) &&
	    can_write(p + 2 * pg));

	q = p + 4 * pg;
	munmap(p + 3 * pg, pg);
	errno = 0;
	check("mprotect of pages that are not mapped fails with ENOMEM",
	    mprotect(p + 2 * pg, 2 * pg, PROT_READ) == -1 &&
	    errno == ENOMEM && can_write(p + 2 * pg));
	errno = 0;
	check("mprotect of an address that is not aligned fails with EINVAL",
	    mprotect(p + 1, pg, PROT_READ) == -1 && errno == EINVAL);
	(void)q;
	munmap(p, 3 * pg);

	return failures != 0;
}
