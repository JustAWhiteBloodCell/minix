/*
 * Check that VFS refuses a path with the length 0.
 *
 * A request with a path gives VFS the address and the length of the path.
 * The length includes the null character at the end, thus libc never sends
 * the length 0. Root cause of the issue: copy_path() (minix/servers/vfs/
 * utility.c) tested the last byte of the path, dest[len - 1], without a test
 * for the length 0. It then read the byte before its buffer. If that byte
 * was 0, VFS used the old contents of its stack as the path. Otherwise the
 * result was ENAMETOOLONG. VFS must give EINVAL.
 *
 * The program sends the messages itself. The requests change nothing if VFS
 * accepts them, except the working directory of this program.
 *
 * Usage: vfs_path_len0
 */
#include <sys/stat.h>

#include <errno.h>
#include <fcntl.h>
#include <lib.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static int failures;

static void
check(const char *name, int call, message *m)
{
	int r, error;

	errno = 0;
	r = _syscall(VFS_PROC_NR, call, m);
	error = errno;
	if (r == -1 && error == EINVAL) {
		printf("ok: %s with a path of length 0 gives EINVAL\n", name);
		return;
	}
	printf("FAIL: %s with a path of length 0 gives %d (%s), not EINVAL\n",
	    name, r, r == -1 ? strerror(error) : "no error");
	failures++;
}

int
main(void)
{
	static const char path[] = "/";
	struct stat sb;
	message m;

	alarm(60);

	/* copy_path(): the path is in the message. */
	memset(&m, 0, sizeof(m));
	m.m_lc_vfs_path.name = (vir_bytes)path;
	m.m_lc_vfs_path.flags = O_RDONLY;
	check("open", VFS_OPEN, &m);

	memset(&m, 0, sizeof(m));
	m.m_lc_vfs_path.name = (vir_bytes)path;
	m.m_lc_vfs_path.mode = F_OK;
	check("access", VFS_ACCESS, &m);

	memset(&m, 0, sizeof(m));
	m.m_lc_vfs_path.name = (vir_bytes)path;
	check("chdir", VFS_CHDIR, &m);

	/* fetch_name(): VFS copies the path from the process. */
	memset(&m, 0, sizeof(m));
	m.m_lc_vfs_stat.name = (vir_bytes)path;
	m.m_lc_vfs_stat.buf = (vir_bytes)&sb;
	check("stat", VFS_STAT, &m);

	/* The two shortest correct paths continue to work. */
	if (access(path, F_OK) != 0) {
		printf("FAIL: access of \"/\": %s\n", strerror(errno));
		failures++;
	}
	if (access("", F_OK) != -1 || errno != ENOENT) {
		printf("FAIL: access of \"\" does not give ENOENT\n");
		failures++;
	}
	return failures != 0;
}
