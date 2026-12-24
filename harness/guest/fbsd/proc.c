/*
 * proc: processes and files of a FreeBSD program (docs/freebsd-compat.md,
 * step 1). It checks:
 *
 *  - fork(2), execve(2) of a MINIX program, and wait4(2) with the exit
 *    status;
 *  - pipe2(2), dup2(2), write(2) and read(2) through a pipe;
 *  - open(2) with O_CREAT and O_CLOEXEC, fcntl(2) F_GETFD and F_GETFL,
 *    lseek(2), fstat(2) (the FreeBSD struct stat) and unlink(2);
 *  - mkdir(2), opendir(3) and readdir(3) (getdirentries(2) with the
 *    FreeBSD struct dirent), rmdir through unlinkat(2) with AT_REMOVEDIR.
 *
 * Root cause that it shows if it fails: the shim translates the flags and
 * structures of FreeBSD to those of MINIX (sys_file.c and sys_exec.c of
 * minix/compat/fbsdshim).
 *
 * It writes a FAIL: line for each failure and exits with status 1 if a
 * check fails.
 */
#include <sys/stat.h>
#include <sys/wait.h>

#include <dirent.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int fail;

#define CHECK(cond, ...) do {						\
	if (!(cond)) {							\
		printf("FAIL: " __VA_ARGS__);				\
		printf("\n");						\
		fail = 1;						\
	}								\
} while (0)

static void
check_fork(void)
{
	int fds[2], st;
	char buf[32];
	ssize_t n;
	pid_t pid;

	CHECK(pipe2(fds, O_CLOEXEC) == 0, "pipe2");
	pid = fork();
	if (pid == 0) {
		dup2(fds[1], 1);
		execl("/bin/echo", "echo", "child", NULL);
		_exit(9);
	}
	close(fds[1]);
	n = read(fds[0], buf, sizeof(buf) - 1);
	CHECK(n == 6 && memcmp(buf, "child\n", 6) == 0,
	    "read from the child: %zd bytes", n);
	close(fds[0]);
	CHECK(waitpid(pid, &st, 0) == pid, "waitpid");
	CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0, "child status 0x%x", st);

	pid = fork();
	if (pid == 0)
		_exit(7);
	CHECK(waitpid(pid, &st, 0) == pid && WEXITSTATUS(st) == 7,
	    "exit status 7: 0x%x", st);
}

static void
check_files(void)
{
	const char *path = "/tmp/fbsd_proc.tmp";
	struct stat sb;
	char buf[8];
	int fd;

	unlink(path);
	fd = open(path, O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0640);
	CHECK(fd >= 0, "open O_CREAT");
	CHECK(fcntl(fd, F_GETFD) == FD_CLOEXEC, "F_GETFD: no FD_CLOEXEC");
	CHECK((fcntl(fd, F_GETFL) & O_ACCMODE) == O_RDWR, "F_GETFL");
	CHECK(write(fd, "abcdef", 6) == 6, "write");
	CHECK(lseek(fd, 2, SEEK_SET) == 2, "lseek");
	CHECK(read(fd, buf, 2) == 2 && memcmp(buf, "cd", 2) == 0, "read");
	CHECK(fstat(fd, &sb) == 0, "fstat");
	CHECK(S_ISREG(sb.st_mode) && (sb.st_mode & 0777) == 0640,
	    "st_mode 0%o", sb.st_mode);
	CHECK(sb.st_size == 6, "st_size %jd", (intmax_t) sb.st_size);
	CHECK(sb.st_nlink == 1, "st_nlink %ju", (uintmax_t) sb.st_nlink);
	CHECK(sb.st_mtim.tv_sec > 1600000000, "st_mtim %jd",
	    (intmax_t) sb.st_mtim.tv_sec);
	close(fd);
	CHECK(stat(path, &sb) == 0 && sb.st_size == 6, "stat");
	CHECK(unlink(path) == 0, "unlink");
	CHECK(access(path, F_OK) != 0, "access after unlink");
}

static void
check_dirs(void)
{
	const char *dir = "/tmp/fbsd_proc.dir";
	char path[64];
	struct dirent *de;
	DIR *d;
	int i, found = 0, fd;

	CHECK(mkdir(dir, 0755) == 0, "mkdir");
	for (i = 0; i < 40; i++) {
		snprintf(path, sizeof(path), "%s/file_with_a_long_name_%02d",
		    dir, i);
		fd = open(path, O_WRONLY | O_CREAT, 0644);
		CHECK(fd >= 0, "create %s", path);
		close(fd);
	}
	d = opendir(dir);
	CHECK(d != NULL, "opendir");
	while (d != NULL && (de = readdir(d)) != NULL) {
		if (strncmp(de->d_name, "file_with_a_long_name_", 22) == 0 &&
		    de->d_namlen == 24 && de->d_type == DT_REG)
			found++;
	}
	if (d != NULL)
		closedir(d);
	CHECK(found == 40, "readdir found %d of 40 files", found);
	for (i = 0; i < 40; i++) {
		snprintf(path, sizeof(path), "%s/file_with_a_long_name_%02d",
		    dir, i);
		unlink(path);
	}
	CHECK(unlinkat(AT_FDCWD, dir, AT_REMOVEDIR) == 0, "rmdir");
}

int
main(int argc, char **argv)
{
	(void) argc;
	check_fork();
	check_files();
	check_dirs();
	printf("%s: %s\n", argv[0], fail ? "FAIL" : "PASS");
	return fail;
}
