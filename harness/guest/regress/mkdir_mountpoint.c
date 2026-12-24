/*
 * mkdir(2) and mknod(2) on a name that exists give EEXIST, also if the name
 * is a mount point or "." or "..".
 *
 * Root cause: last_dir() in VFS changes the last component to "." when it
 * crosses a mount point, and sends "mkdir ." to the root of the mounted file
 * system. libfsdriver answered ENOSYS for a file system without mkdir (devfs,
 * procfs) before it examined the name, also for "." and for an entry that
 * exists. "pkg upgrade" then stopped with "Failed to create /dev: Function
 * not implemented" and "Failed to create /dev/dri".
 */
#include <sys/stat.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static int failures;

static void
check(const char *call, int r, const char *path)
{
	if (r == 0) {
		printf("FAIL: %s %s: success, not EEXIST\n", call, path);
		failures++;
	} else if (errno != EEXIST) {
		printf("FAIL: %s %s: %s, not EEXIST\n", call, path,
		    strerror(errno));
		failures++;
	}
}

int
main(void)
{
	const char *paths[] = { "/dev", "/proc", "/dev/", "/tmp/.", "/tmp/..",
	    "/", "/proc/.", "/dev/pts", "/dev/shm", "/dev/null", "/proc/self" };
	struct stat st;
	size_t i;

	for (i = 0; i < sizeof(paths) / sizeof(paths[0]); i++) {
		if (stat(paths[i], &st) != 0)
			continue;
		check("mkdir", mkdir(paths[i], 0755), paths[i]);
		check("mkfifo", mkfifo(paths[i], 0644), paths[i]);
	}
	if (failures == 0)
		printf("ok: mkdir and mkfifo give EEXIST on mount points\n");
	return failures != 0;
}
