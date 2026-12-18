/*
 * execve of a file that is not a regular file fails with EACCES (POSIX).
 *
 * Shells use the error to tell the user why a command did not start. For
 * EACCES on a directory bash says "Is a directory"; for ENOEXEC it tries to
 * run the file as a script.
 *
 * VFS gave ENOEXEC for a directory, a FIFO and a device.
 */
#include <sys/stat.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define FIFO "/tmp/exec_notreg.fifo"

static int failures;

static void
try(const char *path)
{
	char *argv[] = { (char *)path, NULL };
	char *envp[] = { NULL };

	execve(path, argv, envp);
	if (errno == EACCES) {
		printf("ok: %s: %s\n", path, strerror(errno));
	} else {
		printf("FAIL: %s: %s, want EACCES\n", path, strerror(errno));
		failures++;
	}
}

int
main(void)
{
	unlink(FIFO);
	if (mkfifo(FIFO, 0700) != 0) {
		perror("mkfifo");
		return 2;
	}
	try("/");
	try("/tmp");
	try(FIFO);
	try("/dev/null");
	unlink(FIFO);
	return failures != 0;
}
