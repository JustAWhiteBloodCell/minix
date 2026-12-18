/*
 * /dev/fd/N, /dev/stdin, /dev/stdout and /dev/stderr. An open of /dev/fd/N
 * duplicates descriptor N of the process, as dup(2) does: the new descriptor
 * shares the open file and its offset. The access mode of the open must be
 * a subset of the access mode of descriptor N. Programs use these names to
 * give a descriptor to a program that wants a file name: for example
 * "cmd /dev/stdin", and the process substitution of bash and ksh.
 *
 * Root cause that the checks show: MINIX had no /dev/fd and no such open.
 * The device nodes use the major FDESC_MAJOR (minor N); VFS does the
 * duplication at the open and sends no request to a driver.
 */
#include <sys/stat.h>

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int failures;

static void
check(const char *what, int ok)
{
	printf("%s: %s\n", ok ? "ok" : "FAIL", what);
	failures += !ok;
}

int
main(void)
{
	char path[32], buf[16];
	int p[2], fd, nfd, flags;
	struct stat st;

	alarm(30);

	check("/dev/fd/0 exists", stat("/dev/fd/0", &st) == 0 &&
	    S_ISCHR(st.st_mode));
	check("/dev/stdin, /dev/stdout and /dev/stderr exist",
	    stat("/dev/stdin", &st) == 0 && stat("/dev/stdout", &st) == 0 &&
	    stat("/dev/stderr", &st) == 0);

	/* A pipe: write through /dev/fd/N of the write end. */
	pipe(p);
	snprintf(path, sizeof(path), "/dev/fd/%d", p[1]);
	nfd = open(path, O_WRONLY);
	check("open /dev/fd/N of a pipe", nfd >= 0 && nfd != p[1]);
	if (nfd >= 0) {
		write(nfd, "pipe", 4);
		memset(buf, 0, sizeof(buf));
		read(p[0], buf, 4);
		check("the new descriptor writes to the pipe",
		    strcmp(buf, "pipe") == 0);
		close(nfd);
	}

	/* A file: the new descriptor shares the offset. */
	fd = open("/etc/passwd", O_RDONLY);
	lseek(fd, 5, SEEK_SET);
	snprintf(path, sizeof(path), "/dev/fd/%d", fd);
	nfd = open(path, O_RDONLY | O_CLOEXEC);
	check("open /dev/fd/N of a file", nfd >= 0);
	if (nfd >= 0) {
		check("the descriptors share the offset",
		    lseek(nfd, 0, SEEK_CUR) == 5);
		flags = fcntl(nfd, F_GETFD);
		check("O_CLOEXEC applies to the new descriptor",
		    flags >= 0 && (flags & FD_CLOEXEC));
		check("FD_CLOEXEC of descriptor N does not change",
		    !(fcntl(fd, F_GETFD) & FD_CLOEXEC));
		close(nfd);
	}

	/* The access mode must be a subset of the mode of descriptor N. */
	check("O_WRONLY of a read-only descriptor gives EACCES",
	    open(path, O_WRONLY) == -1 && errno == EACCES);
	check("O_RDWR of a read-only descriptor gives EACCES",
	    open(path, O_RDWR) == -1 && errno == EACCES);
	close(fd);
	check("a closed descriptor gives EBADF",
	    open(path, O_RDONLY) == -1 && errno == EBADF);

	/* /dev/stdin is descriptor 0. */
	fd = open("/etc/passwd", O_RDONLY);
	dup2(fd, 0);
	close(fd);
	nfd = open("/dev/stdin", O_RDONLY);
	memset(buf, 0, sizeof(buf));
	check("/dev/stdin reads descriptor 0", nfd >= 0 &&
	    read(nfd, buf, 5) == 5 && strncmp(buf, "root:", 5) == 0);

	return failures != 0;
}
