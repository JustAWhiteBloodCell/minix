/*
 * Checks the operations of a file system in the directory of the argument:
 * files with holes, large files, truncation, names, links, renames, modes,
 * times, directories, mappings and the start of a program.
 *
 * Without -v, the program does all the checks and leaves the files "data" (a
 * known pattern), "link" (a symbolic link to it) and "dir" with 500 files.
 * With -v, it examines only these files, for example after a new mount.
 */
#include <sys/types.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/wait.h>
#include <dirent.h>
#include <err.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define TIME_LIMIT	60		/* seconds */
#define DATA_SIZE	(3 * 1048576 + 12345)	/* has indirect blocks */
#define DIR_FILES	500

static int failures;

#define CHECK(cond, ...) do {						\
	if (!(cond)) {							\
		int e_ = errno;						\
		printf("FAIL: line %d: ", __LINE__);			\
		printf(__VA_ARGS__);					\
		printf(" (%s)\n", strerror(e_));			\
		failures++;						\
	}								\
} while (0)

/* The byte of the pattern at a position. */
static unsigned char
pat(off_t pos)
{

	return (unsigned char)(pos * 7 + (pos >> 9) + (pos >> 17));
}

static void
write_data(const char *name)
{
	static unsigned char buf[70001];	/* not a block size */
	off_t pos = 0;
	size_t n, i;
	int fd;

	fd = open(name, O_RDWR | O_CREAT | O_TRUNC, 0644);
	CHECK(fd >= 0, "create %s", name);
	while (pos < DATA_SIZE) {
		n = sizeof(buf);
		if (pos + (off_t)n > DATA_SIZE)
			n = DATA_SIZE - pos;
		for (i = 0; i < n; i++)
			buf[i] = pat(pos + i);
		if (write(fd, buf, n) != (ssize_t)n) {
			CHECK(0, "write %s at %lld", name, (long long)pos);
			break;
		}
		pos += n;
	}
	CHECK(fsync(fd) == 0, "fsync");
	CHECK(close(fd) == 0, "close");
}

static void
check_data(const char *name)
{
	static unsigned char buf[33333];
	struct stat st;
	unsigned char *map;
	off_t pos = 0;
	ssize_t n, i;
	int fd, bad = 0;

	fd = open(name, O_RDONLY);
	CHECK(fd >= 0, "open %s", name);
	if (fd < 0)
		return;
	CHECK(fstat(fd, &st) == 0 && st.st_size == DATA_SIZE, "size of %s",
	    name);
	while ((n = read(fd, buf, sizeof(buf))) > 0) {
		for (i = 0; i < n; i++)
			bad += buf[i] != pat(pos + i);
		pos += n;
	}
	CHECK(n == 0 && pos == DATA_SIZE, "read %s: end at %lld", name,
	    (long long)pos);
	CHECK(bad == 0, "%d bad bytes in %s", bad, name);

	map = mmap(NULL, DATA_SIZE, PROT_READ, MAP_PRIVATE, fd, 0);
	CHECK(map != MAP_FAILED, "mmap %s", name);
	if (map != MAP_FAILED) {
		for (bad = 0, pos = 0; pos < DATA_SIZE; pos++)
			bad += map[pos] != pat(pos);
		CHECK(bad == 0, "%d bad bytes in the mapping", bad);
		munmap(map, DATA_SIZE);
	}
	close(fd);
}

static int
count_dir(const char *name)
{
	struct dirent *de;
	DIR *dir;
	int n = 0;

	if ((dir = opendir(name)) == NULL)
		return -1;
	while ((de = readdir(dir)) != NULL)
		n += de->d_name[0] == 'f';
	closedir(dir);
	return n;
}

static void
verify(void)
{
	char buf[64];
	ssize_t n;

	check_data("data");
	n = readlink("link", buf, sizeof(buf));
	CHECK(n == 4 && memcmp(buf, "data", 4) == 0, "readlink gives %zd", n);
	check_data("link");
	CHECK(count_dir("dir") == DIR_FILES, "%d files in dir",
	    count_dir("dir"));
}

/* A file with holes, and a new size. */
static void
holes(void)
{
	static char buf[65536], zero[65536];
	struct stat st;
	int fd;

	fd = open("hole", O_RDWR | O_CREAT, 0600);
	CHECK(pwrite(fd, "end", 3, 10000000) == 3, "write after a hole");
	CHECK(fstat(fd, &st) == 0 && st.st_size == 10000003, "size %lld",
	    (long long)st.st_size);
	CHECK(st.st_blocks < 1000, "a hole has %lld blocks",
	    (long long)st.st_blocks);
	CHECK(pread(fd, buf, sizeof(buf), 5000000) == sizeof(buf) &&
	    memcmp(buf, zero, sizeof(buf)) == 0, "a hole is not zero");

	/* The part after a smaller size must be zero when it comes back. */
	memset(buf, 'x', sizeof(buf));
	CHECK(pwrite(fd, buf, sizeof(buf), 0) == sizeof(buf), "write");
	CHECK(ftruncate(fd, 1000) == 0, "ftruncate to 1000");
	CHECK(ftruncate(fd, 50000) == 0, "ftruncate to 50000");
	memset(buf, 'y', sizeof(buf));
	CHECK(pread(fd, buf, sizeof(buf), 0) == 50000, "read of 50000");
	CHECK(buf[999] == 'x' && memcmp(buf + 1000, zero, 49000) == 0,
	    "old data after the truncation");
	close(fd);
	CHECK(unlink("hole") == 0, "unlink hole");
}

static void
names(void)
{
	char name[300];
	struct stat a, b;
	int fd;

	CHECK(link("data", "hard") == 0, "link");
	CHECK(stat("data", &a) == 0 && stat("hard", &b) == 0 &&
	    a.st_ino == b.st_ino && a.st_nlink == 2, "link count %d",
	    (int)a.st_nlink);
	CHECK(rename("hard", "data") == 0 && stat("hard", &b) == 0,
	    "a rename between links to one file must do nothing");
	CHECK(unlink("hard") == 0, "unlink hard");
	CHECK(symlink("data", "link") == 0, "symlink");

	memset(name, 'n', sizeof(name));
	name[255] = '\0';
	fd = open(name, O_CREAT | O_EXCL | O_WRONLY, 0600);
	CHECK(fd >= 0, "a name of 255 bytes");
	close(fd);
	CHECK(open(name, O_CREAT | O_EXCL | O_WRONLY, 0600) == -1 &&
	    errno == EEXIST, "O_EXCL of an existing file");
	CHECK(unlink(name) == 0, "unlink of the long name");

	/* An open file without a name keeps its data. */
	fd = open("gone", O_CREAT | O_RDWR, 0600);
	CHECK(write(fd, "abc", 3) == 3 && unlink("gone") == 0, "unlink");
	CHECK(pread(fd, name, 3, 0) == 3 && memcmp(name, "abc", 3) == 0,
	    "read after the unlink");
	close(fd);
	CHECK(access("gone", F_OK) == -1 && errno == ENOENT, "gone is there");
}

static void
dirs(void)
{
	char name[64], cwd[1024];
	struct stat st;
	int i, fd;

	CHECK(mkdir("dir", 0755) == 0, "mkdir");
	for (i = 0; i < DIR_FILES * 2; i++) {
		snprintf(name, sizeof(name), "dir/f%d", i);
		fd = open(name, O_CREAT | O_WRONLY, 0644);
		CHECK(fd >= 0, "create %s", name);
		close(fd);
	}
	CHECK(count_dir("dir") == DIR_FILES * 2, "%d files", count_dir("dir"));
	for (i = 0; i < DIR_FILES; i++) {
		snprintf(name, sizeof(name), "dir/f%d", i * 2);
		CHECK(unlink(name) == 0, "unlink %s", name);
	}
	CHECK(rmdir("dir") == -1 && errno == ENOTEMPTY, "rmdir of a full dir");

	CHECK(mkdir("a", 0755) == 0 && mkdir("a/b", 0755) == 0 &&
	    mkdir("c", 0755) == 0, "mkdir a/b");
	CHECK(rename("a", "a/b/x") == -1 && errno == EINVAL,
	    "a directory into itself");
	CHECK(rename("a/b", "c/d") == 0, "rename of a directory");
	CHECK(stat("a", &st) == 0 && st.st_nlink == 2, "links of a: %d",
	    (int)st.st_nlink);
	CHECK(stat("c", &st) == 0 && st.st_nlink == 3, "links of c: %d",
	    (int)st.st_nlink);
	CHECK(chdir("c/d") == 0 && getcwd(cwd, sizeof(cwd)) != NULL &&
	    strcmp(cwd + strlen(cwd) - 4, "/c/d") == 0, "getcwd");
	CHECK(chdir("../..") == 0, "chdir ../..");
	CHECK(rmdir("c/d") == 0 && rmdir("c") == 0 && rmdir("a") == 0,
	    "rmdir");
}

static void
attributes(void)
{
	struct timespec ts[2] = { { 1000000000, 123456789 },
	    { 1100000000, 987654321 } };
	struct statvfs sv;
	struct stat st;

	CHECK(close(open("attr", O_CREAT | O_WRONLY, 0640)) == 0, "create");
	CHECK(chown("attr", 12, 34) == 0 && chmod("attr", 04751) == 0,
	    "chown, chmod");
	CHECK(stat("attr", &st) == 0 && st.st_uid == 12 && st.st_gid == 34 &&
	    (st.st_mode & 07777) == 04751, "mode %o owner %d:%d",
	    (int)st.st_mode, (int)st.st_uid, (int)st.st_gid);
	CHECK(chown("attr", 13, 34) == 0 && stat("attr", &st) == 0 &&
	    (st.st_mode & 07777) == 0751, "chown keeps the set-user-ID bit");
	CHECK(utimensat(AT_FDCWD, "attr", ts, 0) == 0 &&
	    stat("attr", &st) == 0 && st.st_atime == 1000000000 &&
	    st.st_mtime == 1100000000 && st.st_mtimespec.tv_nsec / 1000 ==
	    987654, "times %lld %lld.%09ld", (long long)st.st_atime,
	    (long long)st.st_mtime, (long)st.st_mtimespec.tv_nsec);
	CHECK(unlink("attr") == 0, "unlink");

	CHECK(mkfifo("fifo", 0600) == 0 && lstat("fifo", &st) == 0 &&
	    S_ISFIFO(st.st_mode) && unlink("fifo") == 0, "mkfifo");
	CHECK(mknod("dev", S_IFCHR | 0600, makedev(5, 7)) == 0 &&
	    lstat("dev", &st) == 0 && st.st_rdev == makedev(5, 7) &&
	    unlink("dev") == 0, "mknod");
	CHECK(statvfs(".", &sv) == 0 && sv.f_bfree > 0 &&
	    sv.f_bfree < sv.f_blocks && sv.f_namemax == 255, "statvfs");
}

/* Start a program that is a file of the file system. */
static void
program(void)
{
	int status = -1;
	pid_t pid;

	CHECK(system("cp /bin/sh prog && chmod 755 prog") == 0, "cp");
	if ((pid = fork()) == 0) {
		alarm(TIME_LIMIT);
		execl("./prog", "prog", "-c", "exit 7", (char *)NULL);
		_exit(1);
	}
	CHECK(waitpid(pid, &status, 0) == pid && WIFEXITED(status) &&
	    WEXITSTATUS(status) == 7, "exec: status 0x%x", status);
	CHECK(unlink("prog") == 0, "unlink");
}

int
main(int argc, char *argv[])
{
	int only_verify = argc > 2 && strcmp(argv[1], "-v") == 0;

	alarm(TIME_LIMIT);
	if (argc < 2 || chdir(argv[argc - 1]) != 0)
		err(1, "chdir");
	umask(0);
	if (!only_verify) {
		write_data("data");
		holes();
		names();
		dirs();
		attributes();
		program();
	}
	verify();
	return failures != 0;
}
