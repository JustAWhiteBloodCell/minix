/*
 * Checks a file system with parallel processes: ufs_stress DIR PROCS SECONDS.
 *
 * Each process makes, writes, reads, renames and removes files in a directory
 * of its own, and in a directory that all the processes use. The file server
 * does these requests in different threads at the same time: an error in the
 * locks shows as wrong data, a wrong error number, a request that does not
 * end, or an error that fsck_ffs finds later.
 */
#include <sys/types.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <err.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define EXTRA_TIME	60	/* seconds after which a request hangs */
#define MAX_WORDS	50000
#define FILES		20

static int id;

static void
fail(const char *what, const char *name)
{

	printf("FAIL: process %d: %s %s: %s\n", id, what, name,
	    strerror(errno));
	fflush(stdout);
	_exit(1);
}

/* Write a file whose words tell the process, the turn and the position. */
static void
make(const char *name, unsigned int turn, int words)
{
	static unsigned int buf[MAX_WORDS];
	int fd, i;

	for (i = 0; i < words; i++)
		buf[i] = (unsigned int)id << 28 ^ turn << 16 ^ i;
	if ((fd = open(name, O_CREAT | O_TRUNC | O_RDWR, 0644)) < 0)
		fail("create", name);
	if (write(fd, buf, words * 4) != words * 4)
		fail("write", name);
	if (close(fd) != 0)
		fail("close", name);
}

static void
check(const char *name, unsigned int turn, int words)
{
	static unsigned int buf[MAX_WORDS + 1];
	int fd, i;

	if ((fd = open(name, O_RDONLY)) < 0)
		fail("open", name);
	errno = 0;
	if (read(fd, buf, sizeof(buf)) != words * 4)
		fail("size of", name);
	for (i = 0; i < words; i++)
		if (buf[i] != ((unsigned int)id << 28 ^ turn << 16 ^ i))
			fail("data of", name);
	close(fd);
}

static void
work(time_t end)
{
	char own[32], name[64], to[64];
	unsigned int turn;
	int i, fd, words[FILES];

	srandom(id + 1);
	snprintf(own, sizeof(own), "own%d", id);
	if (mkdir(own, 0755) != 0)
		fail("mkdir", own);
	for (turn = 0; turn == 0 || time(NULL) < end; turn++) {
		for (i = 0; i < FILES; i++) {
			words[i] = random() % (i == 0 ? MAX_WORDS : 3000) + 1;
			snprintf(name, sizeof(name), "%s/f%d", own, i);
			make(name, turn, words[i]);
		}
		for (i = 0; i < FILES; i++) {
			/* The other processes use the same directory. */
			snprintf(name, sizeof(name), "%s/f%d", own, i);
			snprintf(to, sizeof(to), "shared/p%df%d", id, i);
			if (rename(name, to) != 0)
				fail("rename", name);
			check(to, turn, words[i]);
			if (unlink(to) != 0)
				fail("unlink", to);

			/* All the processes make and remove these names. */
			snprintf(name, sizeof(name), "shared/any%d", i);
			fd = open(name, O_CREAT | O_RDWR, 0644);
			if (fd < 0)
				fail("create", name);
			if (write(fd, own, 4) != 4)
				fail("write", name);
			close(fd);
			snprintf(to, sizeof(to), "shared/any%d",
			    (int)(random() % FILES));
			if (rename(name, to) != 0 && errno != ENOENT)
				fail("rename", name);
			if (unlink(to) != 0 && errno != ENOENT)
				fail("unlink", to);
		}
	}
	if (rmdir(own) != 0)
		fail("rmdir", own);
	_exit(0);
}

int
main(int argc, char *argv[])
{
	char name[64];
	int i, procs, seconds, status, failures = 0;
	time_t end;

	if (argc != 4)
		errx(1, "usage: ufs_stress DIR PROCS SECONDS");
	procs = atoi(argv[2]);
	seconds = atoi(argv[3]);
	if (chdir(argv[1]) != 0 || mkdir("shared", 0777) != 0)
		err(1, "%s", argv[1]);
	end = time(NULL) + seconds;
	for (id = 0; id < procs; id++)
		if (fork() == 0) {
			alarm(seconds + EXTRA_TIME);
			work(end);
		}
	alarm(seconds + EXTRA_TIME + 5);
	while (wait(&status) > 0)
		if (status != 0) {
			printf("FAIL: a process ends with 0x%x\n", status);
			failures++;
		}
	for (i = 0; i < FILES; i++) {
		snprintf(name, sizeof(name), "shared/any%d", i);
		(void)unlink(name);
	}
	if (rmdir("shared") != 0) {
		printf("FAIL: rmdir shared: %s\n", strerror(errno));
		failures++;
	}
	return failures != 0;
}
