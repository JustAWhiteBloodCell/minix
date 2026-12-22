/*
 * Kill processes that wait for a page or a mapping of a file: 'fault_kill SECONDS'.
 *
 * Some parents make children that map and read a file of procfs without an end, and
 * kill each child after a short time that changes. VM asks VFS for the file of each
 * mapping and for each page.
 *
 * Root cause of the failure: PM removes a killed process from the kernel before it
 * tells VM to free the memory of the process. If the reply of VFS came in that time,
 * VM ended the page fault of the process or sent it the result of mmap(2). The kernel
 * refused this, and VM stopped: "VM: end of page fault of ... failed: -202" or "VM:
 * mmap_file_cont: ipc_send() failed".
 */
#include <sys/mman.h>
#include <sys/wait.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

#define PARENTS		6
#define PAGE		4096

static void
fault(void)
{
	char *p;
	int fd;

	for (;;) {
		if ((fd = open("/proc/meminfo", O_RDONLY)) == -1)
			_exit(1);
		p = mmap(NULL, PAGE, PROT_READ, MAP_FILE | MAP_PRIVATE, fd, 0);
		if (p == MAP_FAILED)
			_exit(2);
		close(fd);
		(void)*(volatile char *)p;
		munmap(p, PAGE);
	}
}

static int
parent(int seed, time_t end)
{
	volatile int spin;
	pid_t pid;
	int n, status;

	srandom(seed);
	for (n = 0; time(NULL) < end; n++) {
		if ((pid = fork()) == -1) {
			perror("FAIL: fork");
			return 1;
		}
		if (pid == 0)
			fault();
		for (spin = random() % 200000; spin > 0; spin--)
			;
		kill(pid, SIGKILL);
		if (waitpid(pid, &status, 0) != pid || !WIFSIGNALED(status) ||
		    WTERMSIG(status) != SIGKILL) {
			printf("FAIL: status 0x%x of a killed child\n", status);
			return 1;
		}
	}
	return n > 0 ? 0 : 1;
}

int
main(int argc, char **argv)
{
	time_t end = time(NULL) + (argc > 1 ? atoi(argv[1]) : 10);
	int i, status, r = 0;

	for (i = 0; i < PARENTS; i++)
		if (fork() == 0)
			_exit(parent(i + 1, end));
	while (wait(&status) > 0)
		if (status != 0)
			r = 1;
	printf("%s: page faults of killed processes\n", r ? "FAIL" : "ok");
	return r;
}
