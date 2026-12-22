/*
 * VFS keeps names and attributes of files (minix/servers/vfs/cache.c), so that
 * stat(2) and fstat(2) do not go to the file system. A call that starts after
 * a change is complete must see the change.
 *
 * The risk is a reply of the file system that is older than a change: a
 * process does stat(), another process changes the file, and then the old reply
 * goes into the cache. All later calls then see the old state. VFS does not
 * keep a reply if a change started or ended after its request.
 *
 * In each check one process makes changes and counts them in shared memory, and
 * PROCS processes look at the files:
 *   grow     a write makes a file longer: stat and fstat never give less than
 *            the length before the call.
 *   replace  rename() puts a new file in the place of the old one: the name
 *            always exists, and it is never an older file.
 *   exist    a file is made and removed.
 *   dir      a directory gets a different name: the names in it move with it.
 *   links    a file gets and loses a second name: the link count is correct.
 *   search   a directory loses and gets its search permission.
 *   mode     the permissions of a file change.
 * If the count is the same before and after a call, the call must give the
 * state of that count. One process then makes each change and looks at the
 * result (the check 'one').
 *
 * Usage: vfs_cache, as root
 */
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/wait.h>

#include <err.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define PROCS		3
#define CHECK_MS	1000	/* the time of one check */
#define TIME_LIMIT	15	/* seconds for one process */
#define USER		32767	/* a user that is not root */

/* The changes that are complete. For checks with two states, a change starts
 * with an odd count and ends with an even count.
 */
static volatile unsigned *count, *stop;

static void
must(int ok, const char *what)
{
	if (!ok)
		err(1, "%s", what);
}

static void
make_file(const char *name, off_t size)
{
	int fd;

	must((fd = open(name, O_CREAT | O_TRUNC | O_RDWR, 0644)) >= 0, name);
	must(ftruncate(fd, size) == 0, "ftruncate");
	must(close(fd) == 0, "close");
}

/* The changes. 'n' is the number of the change, from 1. */
static void
grow(unsigned n)
{
	static int fd = -1;

	(void) n;
	if (fd < 0)
		must((fd = open("grow", O_WRONLY | O_APPEND)) >= 0, "grow");
	must(write(fd, "x", 1) == 1, "write");
}

static void
replace(unsigned n)
{
	make_file("new", n);
	must(rename("new", "replace") == 0, "rename");
}

static void
exist(unsigned n)
{
	if (n % 2)
		make_file("exist", 0);
	else
		must(unlink("exist") == 0, "unlink");
}

static void
dir(unsigned n)
{
	must((n % 2 ? rename("d1", "d2") : rename("d2", "d1")) == 0, "rename");
}

static void
links(unsigned n)
{
	must((n % 2 ? link("links", "links2") : unlink("links2")) == 0, "link");
}

static void
search(unsigned n)
{
	must(chmod("s", n % 2 ? 0700 : 0755) == 0, "chmod");
}

static void
mode(unsigned n)
{
	must(chmod("mode", n % 2 ? 0600 : 0644) == 0, "chmod");
}

/* The looks. Return 0 if the state is not the state after change 'n'. */
static int
see_grow(unsigned n)
{
	static int fd = -1;
	struct stat a, b;

	if (fd < 0)
		must((fd = open("grow", O_RDONLY)) >= 0, "grow");
	must(fstat(fd, &a) == 0 && stat("grow", &b) == 0, "stat");
	return a.st_size >= n && b.st_size >= n;
}

static int
see_replace(unsigned n)
{
	struct stat st;

	if (stat("replace", &st) != 0 || st.st_size < n)
		return 0;
	/* Change k makes the file with k bytes. It can lose its name between the
	 * lookup and the reply, but only when the next change has started.
	 */
	return st.st_nlink >= 1 || *count > 2 * (unsigned)st.st_size;
}

static int
gives(const char *name, int error)
{
	struct stat st;

	return error == 0 ? stat(name, &st) == 0 :
	    stat(name, &st) == -1 && errno == error;
}

static int
see_exist(unsigned n)
{
	return gives("exist", n % 2 ? 0 : ENOENT);
}

static int
see_dir(unsigned n)
{
	return gives(n % 2 ? "d2/f" : "d1/f", 0) &&
	    gives(n % 2 ? "d1/f" : "d2/f", ENOENT);
}

static int
see_links(unsigned n)
{
	struct stat st;

	return stat("links", &st) == 0 && st.st_nlink == 1 + n % 2;
}

static int
see_search(unsigned n)
{
	return gives("s/f", n % 2 ? EACCES : 0);
}

static int
see_mode(unsigned n)
{
	struct stat st;

	return stat("mode", &st) == 0 &&
	    (st.st_mode & 0777) == (n % 2 ? 0600 : 0644);
}

static const struct check {
	const char *name;
	void (*change)(unsigned);
	int (*see)(unsigned);
	int newer;	/* the state can be newer than the count */
} checks[] = {
	{ "grow", grow, see_grow, 1 },
	{ "replace", replace, see_replace, 1 },
	{ "exist", exist, see_exist, 0 },
	{ "dir", dir, see_dir, 0 },
	{ "links", links, see_links, 0 },
	{ "search", search, see_search, 0 },
	{ "mode", mode, see_mode, 0 },
};

/* 'count' is two times the changes that ended, plus one during a change. */
static int
look(const struct check *c)
{
	unsigned before, looks = 0;

	while (!*stop) {
		before = *count;
		__sync_synchronize();
		if (!c->newer && before % 2)
			continue;
		if (!c->see(before / 2)) {
			__sync_synchronize();
			if (c->newer || *count == before) {
				printf("FAIL: %s: old state after change %u\n",
				    c->name, before / 2);
				return 1;
			}
		}
		looks++;
	}
	return looks == 0;
}

static int
run(const struct check *c)
{
	pid_t pids[PROCS];
	struct timeval start, now;
	int i, st, fails = 0;

	*count = *stop = 0;
	fflush(stdout);
	for (i = 0; i < PROCS; i++) {
		must((pids[i] = fork()) >= 0, "fork");
		if (pids[i] == 0) {
			alarm(TIME_LIMIT);
			must(setgid(USER) == 0 && setuid(USER) == 0, "setuid");
			st = look(c);
			fflush(stdout);
			_exit(st);
		}
	}
	gettimeofday(&start, NULL);
	do {
		++*count;
		__sync_synchronize();
		c->change(*count / 2 + 1);
		__sync_synchronize();
		++*count;
		if (!c->newer)
			usleep(*count / 2 % 8 * 50);
		gettimeofday(&now, NULL);
	} while ((now.tv_sec - start.tv_sec) * 1000 +
	    (now.tv_usec - start.tv_usec) / 1000 < CHECK_MS);
	usleep(20000);
	*stop = 1;
	for (i = 0; i < PROCS; i++) {
		must(waitpid(pids[i], &st, 0) == pids[i], "waitpid");
		if (st != 0) {
			printf("FAIL: %s: status 0x%x\n", c->name, st);
			fails++;
		}
	}
	printf("%s: %u changes\n", c->name, *count / 2);
	return fails;
}

static int
one(void)
{
	struct timeval tv[2] = { { 1000, 0 }, { 2000, 0 } };
	struct stat a, b;
	int fd, fails = 0;

#define TEST(what, ok) do {						\
	must(fstat(fd, &a) == 0 && stat("one", &b) == 0, "stat");	\
	if (!(ok) || memcmp(&a, &b, sizeof(a)) != 0) {			\
		printf("FAIL: one: %s\n", what);			\
		fails++;						\
	}								\
} while (0)
	make_file("one", 0);
	must((fd = open("one", O_RDWR)) >= 0, "one");
	TEST("open", b.st_size == 0);
	must(write(fd, "abc", 3) == 3, "write");
	TEST("write", b.st_size == 3);
	must(ftruncate(fd, 1) == 0, "ftruncate");
	TEST("ftruncate", b.st_size == 1);
	must(utimes("one", tv) == 0, "utimes");
	TEST("utimes", b.st_atime == 1000 && b.st_mtime == 2000);
	must(chown("one", 5, 6) == 0, "chown");
	TEST("chown", b.st_uid == 5 && b.st_gid == 6);
	must(pread(fd, &a, 1, 0) == 1, "read");
	TEST("read", b.st_atime != 1000 && b.st_mtime == 2000);
	must(close(open("one", O_WRONLY | O_TRUNC)) == 0, "open");
	TEST("O_TRUNC", b.st_size == 0 && b.st_mtime != 2000);
	must(unlink("one") == 0, "unlink");
	must(fstat(fd, &a) == 0, "fstat");
	if (a.st_nlink != 0 || !gives("one", ENOENT)) {
		printf("FAIL: one: unlink\n");
		fails++;
	}
	must(close(fd) == 0, "close");
	must(symlink("mode", "sym") == 0, "symlink");
	must(lstat("sym", &a) == 0 && stat("sym", &b) == 0 &&
	    lstat("sym", &a) == 0, "lstat");
	if (!S_ISLNK(a.st_mode) || !S_ISREG(b.st_mode)) {
		printf("FAIL: one: symlink\n");
		fails++;
	}
	must(unlink("sym") == 0, "unlink");
	return fails;
}

int
main(void)
{
	char top[] = "vfs_cache.XXXXXX";
	unsigned i;
	int fails;

	count = mmap(NULL, 4096, PROT_READ | PROT_WRITE,
	    MAP_ANON | MAP_SHARED, -1, 0);
	must(count != MAP_FAILED, "mmap");
	stop = count + 1;
	umask(022);
	must(mkdtemp(top) != NULL && chmod(top, 0755) == 0 && chdir(top) == 0,
	    "mkdtemp");
	make_file("grow", 0);
	make_file("replace", 0);
	make_file("links", 0);
	make_file("mode", 0);
	must(mkdir("d1", 0755) == 0 && mkdir("s", 0755) == 0, "mkdir");
	make_file("d1/f", 0);
	make_file("s/f", 0);

	fails = one();
	for (i = 0; i < sizeof(checks) / sizeof(checks[0]); i++)
		fails += run(&checks[i]);

	must(chdir("..") == 0, "chdir");
	(void) execl("/bin/sh", "sh", "-c", fails == 0 ?
	    "rm -rf \"$0\"; echo ok" : "rm -rf \"$0\"; exit 1", top,
	    (char *) NULL);
	return 1;
}
