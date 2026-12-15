/*
 * Check shared memory files: shm_open(3), shm_unlink(3) and memfd_create(2),
 * and shared anonymous mappings. The files are in SHMFS on /dev/shm, and each
 * file is a memory object of VM. A writable shared mapping, read(2), write(2) and other processes must
 * see the same pages.
 */
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define SIZE	(3 * 4096)
#define NAME	"/mxh-shm-test"

static int failures;

static void check(const char *title, int ok)
{
	printf("%s  %s\n", ok ? "PASS" : "FAIL", title);
	fflush(stdout);
	if (!ok)
		failures++;
}

static void *map(int fd, int prot, int flags)
{
	return mmap(NULL, SIZE, prot, flags, fd, 0);
}

static void test_shm_open(void)
{
	char buf[16];
	char *p, *q;
	struct stat st;
	pid_t pid;
	int fd, fd2, status;

	shm_unlink(NAME);
	fd = shm_open(NAME, O_RDWR | O_CREAT | O_EXCL, 0600);
	check("shm_open makes a new object", fd >= 0);
	if (fd < 0)
		return;
	check("ftruncate sets the size",
	    ftruncate(fd, SIZE) == 0 && fstat(fd, &st) == 0 &&
	    st.st_size == SIZE);

	p = map(fd, PROT_READ | PROT_WRITE, MAP_SHARED);
	check("a writable shared mapping of the object", p != MAP_FAILED);
	if (p == MAP_FAILED)
		return;
	check("a new object contains zeros", p[0] == 0 && p[SIZE - 1] == 0);

	strcpy(p + 4096, "parent");
	check("read(2) sees a store to the mapping",
	    pread(fd, buf, 7, 4096) == 7 && !strcmp(buf, "parent"));
	check("the mapping sees write(2)",
	    pwrite(fd, "writes", 7, 8192) == 7 && !strcmp(p + 8192, "writes"));

	pid = fork();
	if (pid == 0) {
		int cfd = shm_open(NAME, O_RDWR, 0);
		char *c;

		if (cfd < 0)
			_exit(1);
		c = map(cfd, PROT_READ | PROT_WRITE, MAP_SHARED);
		if (c == MAP_FAILED || strcmp(c + 4096, "parent") != 0)
			_exit(2);
		strcpy(c, "child");
		_exit(0);
	}
	check("another process maps the object by name",
	    waitpid(pid, &status, 0) == pid && WIFEXITED(status) &&
	    WEXITSTATUS(status) == 0);
	check("the store of the other process is visible",
	    !strcmp(p, "child"));

	q = map(fd, PROT_READ | PROT_WRITE, MAP_PRIVATE);
	check("a private mapping of the object", q != MAP_FAILED);
	if (q != MAP_FAILED) {
		strcpy(q, "copy");
		check("a store to a private mapping does not change the object",
		    !strcmp(p, "child") && !strcmp(q, "copy"));
		munmap(q, SIZE);
	}

	fd2 = shm_open(NAME, O_RDONLY, 0);
	check("shm_open of an object for reading", fd2 >= 0);
	if (fd2 >= 0) {
		errno = 0;
		check("a writable shared mapping needs a writable descriptor",
		    map(fd2, PROT_READ | PROT_WRITE, MAP_SHARED) == MAP_FAILED &&
		    errno == EACCES);
		q = map(fd2, PROT_READ, MAP_SHARED);
		check("a read-only shared mapping", q != MAP_FAILED &&
		    !strcmp(q, "child"));
		if (q != MAP_FAILED) {
			check("mprotect cannot make it writable",
			    mprotect(q, SIZE, PROT_READ | PROT_WRITE) == -1 &&
			    errno == EACCES);
			munmap(q, SIZE);
		}
		close(fd2);
	}

	check("shm_unlink removes the name", shm_unlink(NAME) == 0);
	errno = 0;
	check("shm_open of a removed name fails with ENOENT",
	    shm_open(NAME, O_RDWR, 0) == -1 && errno == ENOENT);
	strcpy(p + 100, "still here");
	check("the mapping stays after shm_unlink",
	    pread(fd, buf, 11, 100) == 11 && !strcmp(buf, "still here"));

	check("ftruncate makes the object smaller", ftruncate(fd, 4096) == 0);
	check("ftruncate makes the object larger", ftruncate(fd, SIZE) == 0);
	memset(buf, 1, sizeof(buf));
	check("pages after a shrink and a growth contain zeros",
	    pread(fd, buf, 7, 8192) == 7 && buf[0] == 0 && buf[6] == 0);

	munmap(p, SIZE);
	close(fd);
}

static void test_names(void)
{
	errno = 0;
	check("shm_open of a name without a slash fails with EINVAL",
	    shm_open("noslash", O_RDWR | O_CREAT, 0600) == -1 &&
	    errno == EINVAL);
	errno = 0;
	check("shm_open of a name with two slashes fails with EINVAL",
	    shm_open("/a/b", O_RDWR | O_CREAT, 0600) == -1 && errno == EINVAL);
}

static void test_memfd(void)
{
	struct dirent *de;
	DIR *dir;
	char *p;
	pid_t pid;
	int fd, status, visible;

	fd = memfd_create("mxh", MFD_CLOEXEC);
	check("memfd_create", fd >= 0);
	if (fd < 0)
		return;
	check("the descriptor of memfd_create has FD_CLOEXEC",
	    fcntl(fd, F_GETFD) == FD_CLOEXEC);

	visible = 0;
	if ((dir = opendir("/dev/shm")) != NULL) {
		while ((de = readdir(dir)) != NULL)
			if (strstr(de->d_name, "memfd") != NULL)
				visible = 1;
		closedir(dir);
	}
	check("the file of memfd_create has no name", !visible);

	p = MAP_FAILED;
	if (ftruncate(fd, SIZE) == 0)
		p = map(fd, PROT_READ | PROT_WRITE, MAP_SHARED);
	check("a writable shared mapping of a memfd", p != MAP_FAILED);
	if (p == MAP_FAILED)
		return;

	pid = fork();
	if (pid == 0) {
		strcpy(p + 4096, "from the child");
		_exit(0);
	}
	check("a shared mapping stays shared after fork",
	    waitpid(pid, &status, 0) == pid && WIFEXITED(status) &&
	    !strcmp(p + 4096, "from the child"));
	munmap(p, SIZE);
	close(fd);
}

static void test_anon(void)
{
	char *p, *q;
	pid_t pid;
	int status;

	p = mmap(NULL, SIZE, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANON,
	    -1, 0);
	q = mmap(NULL, SIZE, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON,
	    -1, 0);
	check("anonymous shared and private mappings",
	    p != MAP_FAILED && q != MAP_FAILED);
	if (p == MAP_FAILED || q == MAP_FAILED)
		return;
	strcpy(p, "before");
	strcpy(q, "before");

	pid = fork();
	if (pid == 0) {
		strcpy(p + 4096, "shared");
		strcpy(q + 4096, "private");
		_exit(0);
	}
	waitpid(pid, &status, 0);
	check("a shared anonymous mapping stays shared after fork",
	    !strcmp(p + 4096, "shared"));
	check("a private anonymous mapping is copied at fork",
	    q[4096] == 0);
	munmap(p, SIZE);
	munmap(q, SIZE);
}

static void test_release(void)
{
	int i, fd, ok = 1;
	char *p;

	/* More files than SHMFS and VM have slots: each file must free its
	 * slots and pages when it is closed.
	 */
	for (i = 0; i < 1000 && ok; i++) {
		if ((fd = memfd_create("loop", 0)) < 0 ||
		    ftruncate(fd, SIZE) != 0) {
			ok = 0;
			break;
		}
		p = map(fd, PROT_READ | PROT_WRITE, MAP_SHARED);
		if (p == MAP_FAILED)
			ok = 0;
		else {
			p[0] = 1;
			p[SIZE - 1] = 1;
			munmap(p, SIZE);
		}
		close(fd);
	}
	check("1000 memfds free their objects", ok);
	if (!ok)
		printf("#   stopped at %d: %s\n", i, strerror(errno));
}

int main(void)
{
	test_shm_open();
	test_names();
	test_memfd();
	test_anon();
	test_release();
	return failures ? 1 : 0;
}
