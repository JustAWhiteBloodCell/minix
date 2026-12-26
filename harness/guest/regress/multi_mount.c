/*
 * Checks a file server with several mounts (RES_MULTIMOUNT), as ZFS needs it:
 * each dataset is a mount of the same server. Run it with multi_mount.sh, which
 * starts the server multi_mount_fs.
 *
 * Root cause: VFS found the mount from the endpoint of the file server, and a
 * file from the endpoint and the inode number. Thus a server could have only one
 * mount, and libfsdriver refused the second one.
 *
 * The file systems of the server have equal inode numbers. The checks show that
 * VFS and VM do not take a file of one mount for the file of a different mount.
 */
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/wait.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define MANY	200		/* mounts at the same time */
#define LEFT	100		/* mounts at the end of the server */
#define PROCS	4		/* processes that mount at the same time */
#define SYNC_TRIES 5		/* counts of the fsync check */

static int failures;
static char *type;

#define FAIL(...) do {							\
	printf("FAIL: " __VA_ARGS__);					\
	printf("\n");							\
	failures++;							\
} while (0)
#define CHECK(ok, ...) do { if (!(ok)) FAIL(__VA_ARGS__); } while (0)
/* The call must fail with the error. */
#define ERROR(call, error) do {						\
	errno = 0;							\
	if ((call) != -1 || errno != (error))				\
		FAIL("%s: errno %d, not %d", #call, errno, (error));	\
} while (0)

static int
do_mount(const char *source, const char *dir)
{

	return minix_mount((char *)source, (char *)dir, 0,
	    MS_EXISTING | MS_SOURCE, type, NULL);
}

static void
must_mount(const char *source, const char *dir)
{

	if (do_mount(source, dir) != 0) {
		printf("FAIL: mount %s on %s: %s\n", source, dir,
		    strerror(errno));
		exit(1);
	}
}

static void
must_umount(const char *dir)
{

	CHECK(minix_umount(dir, 0) == 0, "umount %s: %s", dir, strerror(errno));
}

/* The checksum of multi_mount_fs.c. */
static unsigned long
checksum(const char *s)
{
	unsigned long sum = 0;

	while (*s != '\0')
		sum = sum * 31 % 1000003 + (unsigned char)*s++;
	return sum;
}

static int
is_source(const char *dir, const char *source)
{
	struct statvfs sv;

	return statvfs(dir, &sv) == 0 && sv.f_files == checksum(source) &&
	    strcmp(sv.f_mntfromname, source) == 0;
}

static int
make(const char *path, const char *text)
{
	int fd;

	if ((fd = open(path, O_CREAT | O_RDWR, 0644)) < 0) {
		FAIL("create %s: %s", path, strerror(errno));
		return -1;
	}
	CHECK(write(fd, text, strlen(text)) == (ssize_t)strlen(text),
	    "write %s", path);
	return fd;
}

static int
has(int fd, const char *text)
{
	char buf[64];
	ssize_t n = pread(fd, buf, sizeof(buf), 0);

	return n == (ssize_t)strlen(text) && memcmp(buf, text, n) == 0;
}

/* The entries of the directory have the numbers of stat(2). */
static void
check_entries(const char *dir, int want)
{
	char path[256];
	struct dirent *d;
	struct stat st;
	DIR *dp;
	int n = 0;

	if ((dp = opendir(dir)) == NULL) {
		FAIL("opendir %s: %s", dir, strerror(errno));
		return;
	}
	while ((d = readdir(dp)) != NULL) {
		if (strcmp(d->d_name, "..") == 0)
			continue;
		snprintf(path, sizeof(path), "%s/%s", dir, d->d_name);
		if (stat(path, &st) != 0 || st.st_ino != d->d_fileno)
			FAIL("%s: d_fileno %llu, st_ino %llu", path,
			    (unsigned long long)d->d_fileno,
			    (unsigned long long)st.st_ino);
		n++;
	}
	closedir(dp);
	CHECK(n == want, "%s has %d entries, not %d", dir, n, want);
}

static void
files(void)
{
	struct stat a, b, c, r;
	char *ma, *mb;
	int fa, fb, fc;

	fa = make("a/f", "text of a");
	fb = make("b/f", "text of the file b");
	fc = make("c/f", "c");
	if (fstat(fa, &a) != 0 || fstat(fb, &b) != 0 || stat("c/f", &c) != 0)
		FAIL("stat: %s", strerror(errno));
	CHECK(a.st_ino == b.st_ino && b.st_ino == c.st_ino && a.st_ino == 3,
	    "the files do not have the number 3 of the server: %llu %llu %llu",
	    (unsigned long long)a.st_ino, (unsigned long long)b.st_ino,
	    (unsigned long long)c.st_ino);
	CHECK(a.st_dev != b.st_dev && b.st_dev != c.st_dev &&
	    a.st_dev != c.st_dev, "two mounts have the same st_dev");
	CHECK(stat("a", &r) == 0 && r.st_ino == 1 && r.st_dev == a.st_dev,
	    "the root of a");
	CHECK(a.st_size == 9 && b.st_size == 18 && c.st_size == 1,
	    "the sizes of the files");
	CHECK(has(fa, "text of a") && has(fb, "text of the file b") &&
	    has(fc, "c"), "a file has the text of a different mount");

	/* The page cache of VM. */
	ma = mmap(NULL, 4096, PROT_READ, MAP_PRIVATE, fa, 0);
	mb = mmap(NULL, 4096, PROT_READ, MAP_PRIVATE, fb, 0);
	if (ma == MAP_FAILED || mb == MAP_FAILED)
		FAIL("mmap: %s", strerror(errno));
	else {
		CHECK(strcmp(ma, "text of a") == 0 &&
		    strcmp(mb, "text of the file b") == 0,
		    "a map has the text of a different mount");
		munmap(ma, 4096);
		munmap(mb, 4096);
	}

	/* An open file without a name does not mix with the same inode. */
	CHECK(unlink("a/f") == 0, "unlink: %s", strerror(errno));
	ERROR(open("a/f", O_RDONLY), ENOENT);
	CHECK(has(fa, "text of a") && access("b/f", F_OK) == 0,
	    "unlink of a/f");

	close(fa);
	close(fb);
	close(fc);
	CHECK(rename("b/f", "b/g") == 0, "rename: %s", strerror(errno));
	ERROR(rename("b/g", "c/g"), EXDEV);
	ERROR(rename("b/g", "c/f"), EXDEV);
	ERROR(rename("b/g", "g"), EXDEV);
	ERROR(link("b/g", "c/g"), EXDEV);
	check_entries("a", 2);
	check_entries("b", 3);
	check_entries("c", 3);
	CHECK(unlink("b/g") == 0 && unlink("c/f") == 0, "unlink");
}

static void
paths(void)
{
	char cwd[256], top[256];
	struct stat a, b;
	int fd;

	/* A mount of the server on a directory of the same server. */
	must_mount("nested", "a/dir");
	CHECK(is_source("a/dir", "nested"), "statvfs of the nested mount");
	fd = make("a/dir/n", "nested file");
	close(fd);
	ERROR(access("a/n", F_OK), ENOENT);
	CHECK(stat("a", &a) == 0 && stat("a/dir/..", &b) == 0 &&
	    a.st_dev == b.st_dev && a.st_ino == b.st_ino,
	    "a/dir/.. is not a");
	CHECK(stat("b", &a) == 0 && stat("a/dir/../../b", &b) == 0 &&
	    a.st_dev == b.st_dev, "a/dir/../../b is not b");
	if (getcwd(top, sizeof(top)) == NULL || chdir("a/dir") != 0)
		FAIL("chdir: %s", strerror(errno));
	else {
		strlcat(top, "/a/dir", sizeof(top));
		CHECK(getcwd(cwd, sizeof(cwd)) != NULL &&
		    strcmp(cwd, top) == 0, "getcwd gives %s, not %s", cwd, top);
		ERROR(minix_umount(top, 0), EBUSY);
		CHECK(chdir("../..") == 0, "chdir ../..");
	}
	ERROR(minix_umount("a", 0), EBUSY);
	CHECK(unlink("a/dir/n") == 0, "unlink");
	must_umount("a/dir");
	must_mount("nested", "a/dir");
	must_umount("a/dir");
}

static unsigned long
syncs(const char *dir)
{
	struct statvfs sv;

	return statvfs(dir, &sv) == 0 ? sv.f_ffree : 0;
}

/*
 * Return 1 if an fsync of fd, a file of mount b, syncs b and not a. The
 * update(8) daemon calls sync(2) each 30 seconds, and a sync between two
 * counts also changes them. Thus the check counts again if a changed, a
 * small number of times.
 */
static int
fsync_one_mount(int fd)
{
	unsigned long a, b;
	int tries;

	for (tries = 0; tries < SYNC_TRIES; tries++) {
		a = syncs("a");
		b = syncs("b");
		if (fsync(fd) != 0) {
			FAIL("fsync: %s", strerror(errno));
			return 0;
		}
		if (syncs("b") == b + 1 && syncs("a") == a)
			return 1;
	}
	return 0;
}

static void
states(void)
{
	unsigned long a, b;
	int fd;

	CHECK(is_source("a", "one") && is_source("b", "two") &&
	    is_source("c", "three"), "statvfs gives a different mount");
	ERROR(do_mount("one", "d"), EBUSY);
	ERROR(do_mount("refuse", "d"), ENXIO);

	a = syncs("a");
	b = syncs("b");
	sync();
	CHECK(syncs("a") > a && syncs("b") > b, "sync skips a mount");
	fd = make("b/s", "s");
	CHECK(fsync_one_mount(fd), "fsync syncs a different mount");

	/* The other mounts stay when one goes. */
	ERROR(minix_umount("b", 0), EBUSY);
	must_umount("a");
	CHECK(has(fd, "s") && is_source("c", "three"), "after umount of a");
	CHECK(!is_source("a", "one"), "a is still a mount");
	must_mount("one", "a");
	CHECK(is_source("a", "one"), "a is not a mount again");
	close(fd);
	CHECK(unlink("b/s") == 0, "unlink");
}

/* PROCS processes mount and unmount many sources at the same time. */
static void
many(void)
{
	char dir[32], source[32], text[32];
	int fd, i, p, round, st;

	for (p = 0; p < PROCS; p++) {
		if (fork() != 0)
			continue;
		failures = 0;
		alarm(50);
		for (round = 0; round < 2; round++) {
			for (i = p; i < MANY; i += PROCS) {
				snprintf(dir, sizeof(dir), "m%d", i);
				snprintf(source, sizeof(source), "pool/%d", i);
				(void)mkdir(dir, 0755);
				must_mount(source, dir);
				strlcat(dir, "/f", sizeof(dir));
				if ((fd = make(dir, source)) >= 0)
					close(fd);
			}
			for (i = p; i < MANY; i += PROCS) {
				snprintf(dir, sizeof(dir), "m%d", i);
				snprintf(source, sizeof(source), "pool/%d", i);
				CHECK(is_source(dir, source), "statvfs %s", dir);
				snprintf(text, sizeof(text), "m%d/f", i);
				if ((fd = open(text, O_RDONLY)) < 0 ||
				    !has(fd, source))
					FAIL("%s has a wrong text", text);
				close(fd);
				must_umount(dir);
			}
		}
		fflush(stdout);
		_exit(failures != 0);
	}
	while (wait(&st) > 0)
		if (st != 0)
			FAIL("many: status 0x%x", st);
	for (i = 0; i < MANY; i++) {
		snprintf(dir, sizeof(dir), "m%d", i);
		(void)rmdir(dir);
	}
}

/*
 * A second mount waits until the first mount of the server ends. The server
 * ends during the first mount (source "end"). Root cause: after its wait, the
 * second mount sent its request to the server that had ended. The exit of the
 * server did not see that mount, thus no thread stopped the request: the mount
 * waited for ever with its vmnt locked, and sync(2) waited for that vmnt.
 */
static void
end_mount(void)
{
	pid_t pid;
	int st;

	if ((pid = fork()) == 0)
		_exit(do_mount("end", "d") == 0);
	usleep(300000);
	CHECK(do_mount("one", "a") != 0,
	    "mount on a server that ended works");
	CHECK(waitpid(pid, &st, 0) == pid && WIFEXITED(st) &&
	    WEXITSTATUS(st) == 0, "the mount that ends the server works");
	sync();
}

/*
 * Requests of VFS wait in the kernel for the server when it ends (name "end").
 * Root cause: the kernel took the waiting threads of VFS from the queue of the
 * server, but the first one kept its link to the next one. Its next request,
 * to a different server, failed an assertion of the kernel (a panic).
 */
static void
end_queue(void)
{
	pid_t pid[PROCS * 2];
	struct stat st;
	char path[32];
	int i, j, status;

	/* The kernel takes the threads from the queue in the order of the
	 * process table. The link stays only if this order is not the reverse
	 * of the queue: with more threads, this is more probable.
	 */
	must_mount("one", "a");
	for (i = 0; i < PROCS * 2; i++)
		if ((pid[i] = fork()) == 0)
			_exit(stat("a/end", &st) == 0);
	for (i = 0; i < PROCS * 2; i++)
		CHECK(waitpid(pid[i], &status, 0) == pid[i] &&
		    WIFEXITED(status) && WEXITSTATUS(status) == 0,
		    "stat of a file of the server that ended works");

	/* All threads of VFS make requests to a different server. */
	for (i = 0; i < PROCS * 2; i++) {
		if ((pid[i] = fork()) != 0)
			continue;
		for (j = 0; j < 100; j++) {
			snprintf(path, sizeof(path), "e%d", i);
			if (mkdir(path, 0755) != 0 || rmdir(path) != 0)
				_exit(1);
		}
		_exit(0);
	}
	for (i = 0; i < PROCS * 2; i++)
		CHECK(waitpid(pid[i], &status, 0) == pid[i] &&
		    WIFEXITED(status) && WEXITSTATUS(status) == 0,
		    "mkdir and rmdir after the end of the server");
}

/* multi_mount LABEL DIR checks|leave|gone|endmount|endqueue */
int
main(int argc, char *argv[])
{
	static const char *dirs[] = { "a", "b", "c", "d" };
	char dir[32];
	int fd, i, left;

	if ((argc != 4 && argc != 5) || chdir(argv[2]) != 0)
		return 2;
	/* The optional fourth argument is the number of mounts for "leave". */
	left = argc == 5 ? atoi(argv[4]) : LEFT;
	alarm(55);
	setvbuf(stdout, NULL, _IOLBF, 0);
	type = argv[1];
	for (i = 0; i < 4; i++)
		(void)mkdir(dirs[i], 0755);

	if (strcmp(argv[3], "gone") == 0) {
		/* The server ended with its mounts: they are gone. */
		for (i = 0; i < 4; i++) {
			if ((fd = open(dirs[i], O_RDONLY)) < 0)
				FAIL("open %s: %s", dirs[i], strerror(errno));
			close(fd);
			ERROR(minix_umount(dirs[i], 0), ENOTBLK);
		}
		for (i = 0; i < left; i++) {
			snprintf(dir, sizeof(dir), "m%d", i);
			CHECK(rmdir(dir) == 0, "rmdir %s: %s", dir,
			    strerror(errno));
		}
		sync();
		return failures != 0;
	}

	if (strcmp(argv[3], "endmount") == 0) {
		end_mount();
		return failures != 0;
	}
	if (strcmp(argv[3], "endqueue") == 0) {
		end_queue();
		return failures != 0;
	}

	must_mount("one", "a");
	must_mount("two", "b");
	must_mount("three", "c");
	if (strcmp(argv[3], "leave") == 0) {
		must_mount("nested", "a/dir");
		for (i = 0; i < left; i++) {
			snprintf(dir, sizeof(dir), "m%d", i);
			(void)mkdir(dir, 0755);
			must_mount(dir, dir);
		}
		if (left > 0) {
			snprintf(dir, sizeof(dir), "m%d", left - 1);
			CHECK(is_source(dir, dir), "statvfs %s", dir);
		}
		return failures != 0;
	}
	files();
	paths();
	states();
	many();
	must_umount("a");
	must_umount("b");
	must_umount("c");
	return failures != 0;
}
