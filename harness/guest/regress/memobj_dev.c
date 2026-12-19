/*
 * Check mmap(2) of a character device (CDEV_MMAP). memobj_drv.c gives a
 * memory object of two pages; the process and the driver must see the
 * same pages.
 *
 * mmap(2) of a clone device (an open that gives CDEV_CLONED, as the
 * FreeBSD driver shim does) must work also. The vnode of a clone device is
 * a node of PFS without a mount (v_vmnt is NULL); VFS read the flags of the
 * mount before it examined the file type, and stopped with a page fault.
 *
 * A driver can release an object before VM maps it, if it gives a hold to
 * the process (vm_memobj_give()): a driver of the FreeBSD driver shim
 * drops its VM object at the end of the mmap request.
 *
 * Revoke and pager (vm_memobj_revoke(), vm_memobj_pager()): a GPU driver
 * moves buffers, thus it removes the pages of an object from all mappings,
 * and gives the new pages at the next access. The paged object of the
 * driver (PAGER_OFFSET) gets each page from the driver at the first access;
 * a revoke must remove the pages from all mappings (also the mapping of a
 * child of fork(2)), and the next access must get the page of the next
 * generation. A private copy of a page stays. A failed fault request gives
 * SIGSEGV. Without the revoke of VM, the processes keep the old pages, and
 * the shim cannot do cdev_mgtdev_pager_free_pages() and pmap_remove_all()
 * of LinuxKPI: i915 calls them when it evicts a mapped buffer.
 */
#include <sys/mman.h>
#include <sys/wait.h>

#include <signal.h>
#include <stdlib.h>

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define DEV	"/dev/mobjtest"
#define CLONE	"/dev/mobjclone"
#define PAGER_OFFSET	0x200000

static int failures;

static void check(const char *title, int ok)
{
	printf("%s  %s\n", ok ? "PASS" : "FAIL", title);
	fflush(stdout);
	if (!ok)
		failures++;
}

static int command(int fd, char cmd)
{
	return pwrite(fd, &cmd, 1, 0) == 1;
}

/* A child reads page 0 of 'p' when the parent writes to 'go'. */
static pid_t reader(const char *p, int go[2], int res[2])
{
	char c, buf[32];
	pid_t pid;

	if ((pid = fork()) != 0)
		return pid;
	alarm(20);
	close(go[1]);
	close(res[0]);
	if (read(go[0], &c, 1) != 1)
		_exit(1);
	strncpy(buf, p, sizeof(buf) - 1);
	buf[sizeof(buf) - 1] = '\0';
	(void)write(res[1], buf, sizeof(buf));
	_exit(0);
}

static void pager_checks(int fd)
{
	char buf[32], *p, *priv;
	int go[2], res[2], status;
	pid_t pid;

	p = mmap(NULL, 8192, PROT_READ, MAP_SHARED, fd, PAGER_OFFSET);
	check("mmap of an object with a pager", p != MAP_FAILED);
	if (p == MAP_FAILED)
		return;
	check("the pager gives the pages at the first access",
	    !strcmp(p, "pager page 0 gen 0") &&
	    !strcmp(p + 4096, "pager page 1 gen 0"));

	priv = mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE, fd,
	    PAGER_OFFSET);
	if (priv != MAP_FAILED)
		strcpy(priv, "private copy");

	if (pipe(go) != 0 || pipe(res) != 0) {
		check("pipe", 0);
		return;
	}
	pid = reader(p, go, res);
	close(go[0]);
	close(res[1]);

	check("a revoke of the pages of the object", command(fd, 'r'));
	check("the next access gets the page of the next generation",
	    !strcmp(p, "pager page 0 gen 1") &&
	    !strcmp(p + 4096, "pager page 1 gen 1"));
	(void)write(go[1], "g", 1);
	memset(buf, 0, sizeof(buf));
	check("the revoke reaches the mapping of a child of fork",
	    read(res[0], buf, sizeof(buf)) == sizeof(buf) &&
	    !strcmp(buf, "pager page 0 gen 1"));
	waitpid(pid, &status, 0);
	check("a private copy of a page stays after a revoke",
	    priv != MAP_FAILED && !strcmp(priv, "private copy"));

	check("a revoke after which the pager fails", command(fd, 'f'));
	if ((pid = fork()) == 0) {
		alarm(20);
		_exit(p[0] == 'p' ? 0 : 2);
	}
	check("an access to a page that the pager does not give gives SIGSEGV",
	    pid > 0 && waitpid(pid, &status, 0) == pid &&
	    WIFSIGNALED(status) && WTERMSIG(status) == SIGSEGV);
	/* The pager gives the pages again. */
	command(fd, 'r');
	check("the pager gives the page again after a failed request",
	    !strcmp(p, "pager page 0 gen 1"));

	close(go[1]);
	close(res[0]);
	if (priv != MAP_FAILED)
		munmap(priv, 4096);
	munmap(p, 8192);
}

int main(void)
{
	char buf[16];
	char *p, *q;
	int fd, rfd;

	if ((fd = open(DEV, O_RDWR)) < 0) {
		check("open the test device", 0);
		return 1;
	}

	p = mmap(NULL, 8192, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	check("mmap of a character device", p != MAP_FAILED);
	if (p == MAP_FAILED)
		return 1;
	check("the mapping has the pages of the driver",
	    !strcmp(p, "device page 0") && !strcmp(p + 4096, "device page 1"));

	strcpy(p + 100, "client");
	check("the driver sees a store to the mapping",
	    pread(fd, buf, 7, 100) == 7 && !strcmp(buf, "client"));

	q = mmap(NULL, 4096, PROT_READ, MAP_SHARED, fd, 4096);
	check("mmap of a character device at an offset",
	    q != MAP_FAILED && !strcmp(q, "device page 1"));

	errno = 0;
	check("the driver refuses a range after the end of the object",
	    mmap(NULL, 3 * 4096, PROT_READ, MAP_SHARED, fd, 0) == MAP_FAILED &&
	    errno == EINVAL);

	if ((rfd = open(DEV, O_RDONLY)) >= 0) {
		errno = 0;
		check("a writable shared mapping needs a writable descriptor",
		    mmap(NULL, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, rfd,
		    0) == MAP_FAILED && errno == EACCES);
		close(rfd);
	}

	if ((rfd = open("/dev/null", O_RDWR)) >= 0) {
		errno = 0;
		check("mmap of a device without mmap fails with ENODEV",
		    mmap(NULL, 4096, PROT_READ, MAP_SHARED, rfd, 0) ==
		    MAP_FAILED && errno == ENODEV);
		close(rfd);
	}

	q = mmap(NULL, 4096, PROT_READ, MAP_SHARED, fd, 0x100000);
	check("mmap of an object that the driver gave and released",
	    q != MAP_FAILED && !strcmp(q, "given page"));
	if (q != MAP_FAILED)
		munmap(q, 4096);

	if ((rfd = open(CLONE, O_RDWR)) < 0)
		check("open the clone device", 0);
	else {
		q = mmap(NULL, 4096, PROT_READ, MAP_SHARED, rfd, 0);
		check("mmap of a clone device",
		    q != MAP_FAILED && !strcmp(q, "device page 0"));
		close(rfd);
	}

	pager_checks(fd);

	check("a revoke of a page of an object without a pager",
	    command(fd, 'R'));
	check("the next access gets a new, clear page",
	    p[0] == '\0' && !strcmp(p + 4096, "device page 1"));

	munmap(p, 8192);
	close(fd);
	return failures ? 1 : 0;
}
