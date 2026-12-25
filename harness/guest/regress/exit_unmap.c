/*
 * After wait(2), the files of the child are closed, also the files of its
 * file mappings.
 *
 * "exit_unmap make FILE" writes the file. "exit_unmap run DIR FILE" forks a
 * child that maps the file shared and writable, changes each page, and exits
 * without munmap(2) or msync(2). After waitpid(2), the parent unmounts the
 * file system at DIR at once: the unmount must not give EBUSY. The program
 * then waits and unmounts again, and writes "BUSY" for the count of the
 * script (exit_unmap.sh), which mounts the file system again for each run.
 *
 * Root cause that the check shows: PM told the parent of the exit when VFS
 * had closed the descriptors of the process (exit_notify()), before VM
 * released the memory of the process (vm_exit() in exit_restart()). VM
 * keeps a file of VFS open for each file mapping, and closes it with an
 * asynchronous request to VFS when it releases the memory, after the
 * write-back of the pages. The regress check fork_pagein failed with
 * "FAIL: umount" in about 1 of 10 runs.
 */
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/wait.h>

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define PAGES	4096
#define PAGE	4096

static int
make(const char *path)
{
	static char buf[PAGE];
	long i;
	int fd;

	if ((fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644)) < 0) {
		printf("FAIL: open %s\n", path);
		return 1;
	}
	for (i = 0; i < PAGES; i++) {
		memset(buf, (int)(i & 0xff), sizeof(buf));
		if (write(fd, buf, sizeof(buf)) != sizeof(buf)) {
			printf("FAIL: write\n");
			return 1;
		}
	}
	close(fd);
	return 0;
}

static void
child(const char *path)
{
	volatile unsigned char *map;
	long i;
	int fd;

	if ((fd = open(path, O_RDWR)) < 0) {
		printf("FAIL: open %s\n", path);
		_exit(1);
	}
	map = mmap(NULL, (size_t)PAGES * PAGE, PROT_READ | PROT_WRITE,
	    MAP_SHARED, fd, 0);
	if (map == MAP_FAILED) {
		printf("FAIL: mmap\n");
		_exit(1);
	}
	close(fd);
	for (i = 0; i < PAGES; i++)
		map[i * PAGE]++;
	_exit(0);	/* with the mapping */
}

int
main(int argc, char **argv)
{
	pid_t pid;
	int status;

	alarm(60);
	if (argc == 3 && strcmp(argv[1], "make") == 0)
		return make(argv[2]);
	if (argc != 4 || strcmp(argv[1], "run") != 0) {
		fprintf(stderr, "usage: exit_unmap make FILE | run DIR FILE\n");
		return 2;
	}
	if ((pid = fork()) == 0)
		child(argv[3]);
	if (pid < 0 || waitpid(pid, &status, 0) != pid ||
	    !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
		printf("FAIL: the child\n");
		return 1;
	}
	if (minix_umount(argv[2], 0) == 0)
		return 0;
	if (errno != EBUSY) {
		printf("FAIL: unmount: %s\n", strerror(errno));
		return 1;
	}
	printf("BUSY\n");
	sleep(2);
	if (minix_umount(argv[2], 0) != 0) {
		printf("FAIL: unmount after 2 s: %s\n", strerror(errno));
		return 1;
	}
	return 0;
}
