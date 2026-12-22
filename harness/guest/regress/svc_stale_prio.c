/*
 * Check that the threads of VM do not keep the priority of a request that has
 * its reply.
 *
 * A request of VFS to VM gives the priority of its caller to the thread of VM
 * that receives it (donate_request() in proc.c). Root cause of the issue: this
 * donation ended only when the same thread sent a message to VFS. When VM needs
 * a page of a file for the request, it asks VFS for the page, and a different
 * thread of VM can receive the page and send the reply. The thread that
 * received the request then kept the donation, also when it waited for the next
 * request: it had the priority of a caller that did not wait for it any more.
 * The donation must end when the thread waits for new work.
 *
 * "svc_stale_prio make FILE" writes a file of zeros. "svc_stale_prio run FILE"
 * maps the file (svc_stale_prio.sh mounts the file system again first, so that
 * the pages are not in the cache). Processes of the highest priority call
 * select(2) with the timeout in each page: VFS reads the timeout and asks VM
 * for the page. More than one process does this at a time, so that different
 * threads of VM receive the request and the page. When these processes have
 * ended, no thread named "vm" (sysctl KERN_LWP) must have the highest priority.
 */
#include <sys/param.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/select.h>
#include <sys/sysctl.h>
#include <sys/time.h>
#include <sys/wait.h>

#include <err.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define PAGES		512
#define PAGE		4096
#define CALLERS		8
#define NICE_CALLER	(-20)	/* gives priority HIGHEST */
#define HIGHEST		0

/* Check the priority of each thread of VM. Return the number of failures. */
static int
check_threads(const char *when)
{
	int mib[5] = { CTL_KERN, KERN_LWP, -1, sizeof(struct kinfo_lwp), 0 };
	struct kinfo_lwp *l;
	size_t len, i;
	int n = 0, failed = 0;

	if (sysctl(mib, 5, NULL, &len, NULL, 0) != 0)
		err(1, "sysctl KERN_LWP size");
	if ((l = malloc(len)) == NULL)
		err(1, "malloc");
	mib[4] = len / sizeof(*l);
	if (sysctl(mib, 5, l, &len, NULL, 0) != 0)
		err(1, "sysctl KERN_LWP");
	for (i = 0; i < len / sizeof(*l); i++) {
		if (strcmp(l[i].l_name, "vm") != 0)
			continue;
		n++;
		if (l[i].l_priority == HIGHEST) {
			printf("FAIL: thread %d of VM has priority %d %s\n",
			    l[i].l_lid, l[i].l_priority, when);
			failed++;
		}
	}
	free(l);
	if (n < 2) {
		printf("FAIL: VM has %d threads: start it with vm_threads=N\n",
		    n);
		failed++;
	}
	return failed;
}

static void
make(const char *path)
{
	static char buf[PAGE];
	int fd, i;

	if ((fd = open(path, O_CREAT | O_TRUNC | O_WRONLY, 0644)) < 0)
		err(1, "%s", path);
	for (i = 0; i < PAGES; i++)
		if (write(fd, buf, PAGE) != PAGE)
			err(1, "write");
	if (close(fd) != 0)
		err(1, "close");
}

static void
use_pages(char *map, int caller)
{
	int i;

	if (setpriority(PRIO_PROCESS, 0, NICE_CALLER) != 0)
		err(1, "setpriority");
	for (i = caller; i < PAGES; i += CALLERS)
		if (select(0, NULL, NULL, NULL,
		    (struct timeval *)(void *)(map + i * PAGE)) != 0)
			err(1, "select with the timeout in page %d", i);
}

int
main(int argc, char **argv)
{
	char *map;
	int fd, i, status, failed = 0;

	if (argc != 3)
		errx(2, "usage: svc_stale_prio make|run FILE");
	if (strcmp(argv[1], "make") == 0) {
		make(argv[2]);
		return 0;
	}
	alarm(50);
	if ((fd = open(argv[2], O_RDONLY)) < 0)
		err(1, "%s", argv[2]);
	map = mmap(NULL, PAGES * PAGE, PROT_READ, MAP_PRIVATE, fd, 0);
	if (map == MAP_FAILED)
		err(1, "mmap");
	failed += check_threads("before the requests");
	for (i = 0; i < CALLERS; i++) {
		switch (fork()) {
		case -1:
			err(1, "fork");
		case 0:
			use_pages(map, i);
			_exit(0);
		}
	}
	for (i = 0; i < CALLERS; i++)
		if (wait(&status) == -1 || status != 0)
			errx(1, "a process of high priority failed");
	sleep(1);
	failed += check_threads("after the requests");
	if (!failed)
		printf("ok: no thread of VM keeps the priority of a request\n");
	return failed != 0;
}
