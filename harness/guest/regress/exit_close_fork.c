/*
 * Exits that close files of mappings, while other processes fork:
 * 'exit_close_fork SECONDS'.
 *
 * Some workers fork without an end. Each child maps a file of its worker with
 * MAP_SHARED, changes the pages and exits: the exit makes VM write back the
 * pages and close the file with requests to VFS. The file is in the current
 * directory: use a directory on a disk, where the write-back takes time. The
 * forks of the other workers come at the same time.
 *
 * Root cause of the failure: VM answered VM_EXIT only when VFS had handled the
 * requests of the exit. In that time VM received the VM_FORK of a different
 * thread of PM and replied to it. The kernel gives a reply for PM to the thread
 * whose request VM received, and VM had received both requests: the reply of the
 * fork went to the thread that waited for VM_EXIT, and the late reply of the
 * exit went to the thread of the fork. PM stopped with "do_fork: VM gave
 * endpoint 0 for slot N".
 */
#include <sys/mman.h>
#include <sys/wait.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define WORKERS		8
#define PAGES		64
#define PAGE		4096

static void
child(int fd)
{
	char *p;
	int i;

	p = mmap(NULL, PAGES * PAGE, PROT_READ | PROT_WRITE,
	    MAP_FILE | MAP_SHARED, fd, 0);
	if (p == MAP_FAILED)
		_exit(2);
	for (i = 0; i < PAGES; i++)
		p[i * PAGE] = (char)i;
	_exit(0);
}

static int
worker(int n, time_t end)
{
	char path[64];
	int fd, status, forks = 0;
	pid_t pid;

	snprintf(path, sizeof(path), "exit_close_fork.%d.%d", (int)getppid(),
	    n);
	if ((fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0600)) == -1 ||
	    ftruncate(fd, PAGES * PAGE) == -1) {
		printf("FAIL: worker %d: %s: %s\n", n, path, strerror(errno));
		return 1;
	}
	unlink(path);

	while (time(NULL) < end) {
		if ((pid = fork()) == -1) {
			if (errno == EAGAIN)
				continue;
			printf("FAIL: worker %d: fork: %s\n", n,
			    strerror(errno));
			return 1;
		}
		if (pid == 0)
			child(fd);
		if (waitpid(pid, &status, 0) != pid || !WIFEXITED(status) ||
		    WEXITSTATUS(status) != 0) {
			printf("FAIL: worker %d: child %d: status 0x%x\n", n,
			    (int)pid, status);
			return 1;
		}
		forks++;
	}
	if (forks == 0) {
		printf("FAIL: worker %d made no child\n", n);
		return 1;
	}
	return 0;
}

int
main(int argc, char **argv)
{
	int i, status, failed = 0, seconds;
	pid_t pids[WORKERS];
	time_t end;

	seconds = argc > 1 ? atoi(argv[1]) : 10;
	alarm(seconds + 60);
	end = time(NULL) + seconds;

	for (i = 0; i < WORKERS; i++) {
		if ((pids[i] = fork()) == -1) {
			printf("FAIL: fork of worker %d\n", i);
			return 1;
		}
		if (pids[i] == 0)
			_exit(worker(i, end));
	}
	for (i = 0; i < WORKERS; i++)
		if (waitpid(pids[i], &status, 0) != pids[i] ||
		    !WIFEXITED(status) || WEXITSTATUS(status) != 0)
			failed = 1;

	if (failed)
		return 1;
	printf("ok: exits that close files of mappings while processes fork\n");
	return 0;
}
