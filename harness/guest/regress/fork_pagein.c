/*
 * fork(2) while a different thread of the process waits in a page fault
 * of a file mapping.
 *
 * Root cause that the check shows: a page fault on a page of a file mapping
 * that is not in the cache gives the region a block without memory (phys is
 * MAP_NONE), and VM asks VFS for the page. While VFS reads it, a different
 * thread can fork. The fork copies the region with this block, and then
 * writes the page table of the parent again. VM must not map a block
 * without memory: before the fix, it wrote a present page table entry for
 * MAP_NONE, and the assertion in pt_writemap_entries() stopped VM (the
 * system stops).
 *
 * "fork_pagein make FILE" writes the file. "fork_pagein run FILE" maps it
 * (fork_pagein.sh mounts the file system again first, so that the pages are
 * not in the cache). One thread reads a byte of each page, and the main
 * thread forks until that thread is done. Then the check compares the
 * bytes with the contents of the file.
 */
#include <sys/mman.h>
#include <sys/wait.h>

#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define PAGES	2048
#define PAGE	4096

static volatile unsigned char *map;
static volatile int reader_done;
static unsigned long sum;

static unsigned char pattern(long page)
{
	return (unsigned char)(page * 7 + 3);
}

static void *reader(void *arg)
{
	long i;

	(void)arg;
	for (i = 0; i < PAGES; i++)
		sum += map[i * PAGE] == pattern(i);
	reader_done = 1;
	return NULL;
}

static int make(const char *path)
{
	static unsigned char buf[PAGE];
	long i;
	int fd;

	if ((fd = open(path, O_CREAT | O_TRUNC | O_WRONLY, 0644)) < 0) {
		perror("open");
		return 1;
	}
	for (i = 0; i < PAGES; i++) {
		memset(buf, pattern(i), sizeof(buf));
		if (write(fd, buf, sizeof(buf)) != sizeof(buf)) {
			perror("write");
			return 1;
		}
	}
	return close(fd) != 0;
}

static int run(const char *path)
{
	pthread_t t;
	pid_t pid;
	int fd, status, forks = 0, failures = 0;

	if ((fd = open(path, O_RDONLY)) < 0) {
		perror("open");
		return 1;
	}
	map = mmap(NULL, (size_t)PAGES * PAGE, PROT_READ, MAP_PRIVATE, fd, 0);
	if (map == MAP_FAILED) {
		perror("mmap");
		return 1;
	}
	if (pthread_create(&t, NULL, reader, NULL) != 0) {
		printf("FAIL: pthread_create\n");
		return 1;
	}
	while (!reader_done) {
		if ((pid = fork()) == 0)
			_exit(0);
		if (pid < 0 || waitpid(pid, &status, 0) != pid ||
		    !WIFEXITED(status) || WEXITSTATUS(status) != 0) {
			printf("FAIL: fork %d\n", forks);
			failures++;
			break;
		}
		forks++;
	}
	pthread_join(t, NULL);
	if (sum != PAGES) {
		printf("FAIL: %lu of %d pages have the contents of the file\n",
		    sum, PAGES);
		failures++;
	}
	printf("%d forks during the page faults\n", forks);
	return failures ? 1 : 0;
}

int main(int argc, char **argv)
{
	alarm(120);
	if (argc == 3 && strcmp(argv[1], "make") == 0)
		return make(argv[2]);
	if (argc == 3 && strcmp(argv[1], "run") == 0)
		return run(argv[2]);
	fprintf(stderr, "usage: fork_pagein make|run FILE\n");
	return 2;
}
