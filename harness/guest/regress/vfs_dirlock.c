/*
 * Check that calls which change a directory and lookups of that directory do not wait
 * for each other.
 *
 * Root cause of the failure: rename(2) and open(2) with O_CREAT have the write lock of
 * the directory vnode, and wait until the readers of the mount point leave
 * (upgrade_vmnt_lock()). A stat(2), access(2) or open(2) in the shared mode of VFS had
 * the mount point as a reader and then waited for the directory vnode (use_vnode()).
 * Each waited for the other, and all later calls for the file system waited for the
 * mount point: a parallel make stopped the root file system.
 *
 * 2 processes change the directory and 4 processes look it up, for some seconds. If the
 * processes do not end, the file system of the test directory does not work any more.
 */
#include <sys/stat.h>
#include <sys/wait.h>

#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <time.h>
#include <unistd.h>

#define NPROC	6
#define SECONDS	10
#define LIMIT	25
#define DIR	"dirlock_dir"

static void
work(int i)
{
	struct stat sb;
	char a[32], b[32];
	int fd;

	snprintf(a, sizeof(a), "a%d", i);
	snprintf(b, sizeof(b), "b%d", i);
	switch (i) {
	case 0:				/* rename */
		(void)close(open(a, O_CREAT | O_WRONLY, 0644));
		(void)rename(a, b);
		(void)unlink(b);
		break;
	case 1:				/* create */
		(void)close(open(a, O_CREAT | O_WRONLY, 0644));
		(void)unlink(a);
		break;
	case 2:
		(void)access(".", R_OK);
		break;
	case 3:
		if ((fd = open(".", O_RDONLY)) != -1)
			(void)close(fd);
		break;
	default:
		(void)stat("../" DIR, &sb);
		(void)lstat(".", &sb);
		break;
	}
}

int
main(void)
{
	pid_t pids[NPROC];
	time_t end;
	int i, status, left, waited;

	(void)mkdir(DIR, 0755);
	if (chdir(DIR) != 0) {
		perror(DIR);
		return 1;
	}
	end = time(NULL) + SECONDS;
	for (i = 0; i < NPROC; i++) {
		if ((pids[i] = fork()) == -1) {
			perror("fork");
			return 1;
		}
		if (pids[i] == 0) {
			while (time(NULL) < end)
				work(i);
			_exit(0);
		}
	}
	for (left = NPROC, waited = 0; left > 0 && waited < LIMIT; ) {
		if (waitpid(-1, &status, WNOHANG) > 0) {
			left--;
			continue;
		}
		sleep(1);
		waited++;
	}
	if (left > 0) {
		printf("FAIL: %d of %d processes did not end in %d s\n", left,
		    NPROC, LIMIT);
		return 1;
	}
	(void)chdir("..");
	(void)rmdir(DIR);
	printf("ok\n");
	return 0;
}
