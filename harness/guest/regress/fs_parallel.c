/*
 * A file system with threads does the requests of different processes at the
 * same time. This program checks that each request gets its own correct reply,
 * while other requests change the same directories, inodes and cache blocks:
 *
 *   - Readers read parts of large files that do not change. Each word of a file
 *     tells the file and the position: a reply that goes to the wrong thread of
 *     VFS, or a cache block that another request takes, gives wrong data. The
 *     files together are read in random order, partly from the cache and partly
 *     from the disk, and use the inode, an indirect block and a double indirect
 *     block.
 *   - Openers open files by their name and compare the inode number: the count of
 *     references of an inode changes from 0 to 1 and back on all CPUs.
 *   - Changers make, write, extend, rename, truncate and remove files in the same
 *     directory, and read back what they wrote.
 *
 * Usage: fs_parallel DIR SECONDS
 */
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

#define FILES		4
#define FILE_WORDS	(1280 * 1024)	/* 5 MB: double indirect with 4 KB blocks */
#define NAMES		200		/* more small files than one block has names */
#define BUF_WORDS	(24 * 1024)
#define EXTRA_TIME	60

static unsigned int buf[BUF_WORDS];
static ino_t inos[NAMES];
static const char *dir;
static time_t end;

static void
fail(const char *what, const char *name)
{

	printf("FAIL: %s %s: %s\n", what, name, strerror(errno));
	fflush(stdout);
	_exit(1);
}

static unsigned int
word(int file, unsigned int pos)
{

	return (unsigned int)(file + 1) << 24 ^ pos * 2654435761u;
}

static void
make_files(void)
{
	char name[256];
	unsigned int pos, i;
	struct stat st;
	int f, fd;

	for (f = 0; f < FILES; f++) {
		snprintf(name, sizeof(name), "%s/big%d", dir, f);
		if ((fd = open(name, O_CREAT | O_TRUNC | O_WRONLY, 0644)) < 0)
			fail("create", name);
		for (pos = 0; pos < FILE_WORDS; pos += i) {
			for (i = 0; i < BUF_WORDS && pos + i < FILE_WORDS; i++)
				buf[i] = word(f, pos + i);
			if (write(fd, buf, i * 4) != (ssize_t)i * 4)
				fail("write", name);
		}
		close(fd);
	}
	for (f = 0; f < NAMES; f++) {
		snprintf(name, sizeof(name), "%s/small%d", dir, f);
		if ((fd = open(name, O_CREAT | O_TRUNC | O_WRONLY, 0644)) < 0 ||
		    fstat(fd, &st) != 0)
			fail("create", name);
		inos[f] = st.st_ino;
		close(fd);
	}
}

static void
reader(int id)
{
	char name[256];
	unsigned int pos, n, i;
	int fd[FILES], f;

	for (f = 0; f < FILES; f++) {
		snprintf(name, sizeof(name), "%s/big%d", dir, f);
		if ((fd[f] = open(name, O_RDONLY)) < 0)
			fail("open", name);
	}
	while (time(NULL) < end) {
		f = random() % FILES;
		pos = random() % FILE_WORDS;
		n = random() % 4 == 0 ? random() % BUF_WORDS : random() % 64;
		if (n > FILE_WORDS - pos)
			n = FILE_WORDS - pos;
		if (pread(fd[f], buf, n * 4, (off_t)pos * 4) !=
		    (ssize_t)n * 4)
			fail("size of", "a big file");
		for (i = 0; i < n; i++)
			if (buf[i] != word(f, pos + i)) {
				printf("FAIL: reader %d: file %d, word %u is "
				    "%x, not %x\n", id, f, pos + i, buf[i],
				    word(f, pos + i));
				fflush(stdout);
				_exit(1);
			}
	}
}

static void
opener(int id)
{
	char name[256];
	struct stat st;
	int f, fd;

	while (time(NULL) < end) {
		/* All openers use the same few names, thus the same inodes. */
		f = random() % (random() % 2 ? 3 : NAMES);
		snprintf(name, sizeof(name), "%s/small%d", dir, f);
		if ((fd = open(name, O_RDONLY)) < 0)
			fail("open", name);
		if (fstat(fd, &st) != 0 || st.st_ino != inos[f]) {
			printf("FAIL: opener %d: %s has inode %llu, not %llu\n",
			    id, name, (unsigned long long)st.st_ino,
			    (unsigned long long)inos[f]);
			fflush(stdout);
			_exit(1);
		}
		close(fd);
		snprintf(name, sizeof(name), "%s/none%d", dir, f);
		if (stat(name, &st) == 0 || errno != ENOENT)
			fail("stat of no file", name);
	}
}

static void
changer(int id)
{
	static unsigned int check[4096];
	char name[256], to[256];
	unsigned int i, n;
	struct stat st;
	int fd;

	snprintf(name, sizeof(name), "%s/change%d", dir, id);
	snprintf(to, sizeof(to), "%s/changed%d", dir, id);
	while (time(NULL) < end) {
		n = random() % 4096 + 1;
		for (i = 0; i < n; i++)
			buf[i] = word(id + 100, i);
		if ((fd = open(name, O_CREAT | O_EXCL | O_RDWR, 0644)) < 0)
			fail("create", name);
		if (write(fd, buf, n * 2) != (ssize_t)n * 2 ||
		    write(fd, (char *)buf + n * 2, n * 2) != (ssize_t)n * 2)
			fail("write", name);
		if (rename(name, to) != 0)
			fail("rename", name);
		if (stat(to, &st) != 0 || st.st_size != (off_t)n * 4)
			fail("size of", to);
		if (pread(fd, check, n * 4, 0) != (ssize_t)n * 4 ||
		    memcmp(check, buf, n * 4) != 0)
			fail("data of", to);
		if (ftruncate(fd, 5) != 0 || pread(fd, check, 100, 0) != 5)
			fail("truncate", to);
		if (unlink(to) != 0 || close(fd) != 0)
			fail("unlink", to);
		if (stat(to, &st) == 0 || errno != ENOENT)
			fail("removed file", to);
	}
}

int
main(int argc, char **argv)
{
	static void (*const work[])(int) = {
		reader, opener, reader, changer, reader, opener, changer,
		reader, opener
	};
	const int procs = sizeof(work) / sizeof(work[0]);
	char name[256];
	int i, status, bad = 0;

	if (argc != 3)
		errx(1, "usage: fs_parallel DIR SECONDS");
	dir = argv[1];
	make_files();
	end = time(NULL) + atoi(argv[2]);
	alarm(atoi(argv[2]) + EXTRA_TIME);
	for (i = 0; i < procs; i++)
		switch (fork()) {
		case -1:
			err(1, "fork");
		case 0:
			alarm(atoi(argv[2]) + EXTRA_TIME);
			srandom(i + 1);
			work[i](i);
			_exit(0);
		}
	for (i = 0; i < procs; i++)
		if (wait(&status) < 0 || status != 0)
			bad = 1;
	for (i = 0; i < NAMES; i++) {
		snprintf(name, sizeof(name), "%s/small%d", dir, i);
		(void)unlink(name);
	}
	for (i = 0; i < FILES; i++) {
		snprintf(name, sizeof(name), "%s/big%d", dir, i);
		(void)unlink(name);
	}
	printf(bad ? "FAIL: a process stopped\n" : "ok\n");
	return bad;
}
