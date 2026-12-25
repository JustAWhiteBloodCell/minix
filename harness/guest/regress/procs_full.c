/*
 * When root uses all process slots that it can get, a system service can
 * still start, with threads.
 *
 * Root cause: PM kept the last 2 process slots for root (LAST_FEW), and no
 * slots for the system processes. Many forks of root (a fork bomb, or a large
 * parallel build) took all slots: RS could not start a service, and a service
 * could not start a thread. The system stopped to answer.
 *
 * The program forks children that wait, until fork(2) gives EAGAIN. Then a
 * child that it made first starts the service svc_threads with 16 threads
 * (minix-service, which needs no new slot: it replaces the child). The
 * service writes "ok" to a file.
 */
#include <sys/wait.h>

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define MAXPROCS	8192
#define OUT		"/tmp/procs_full.out"

static pid_t pids[MAXPROCS];

int
main(int argc, char *argv[])
{
	int hold[2], go[2], i, n, status, failures = 0;
	char c, buf[128], conf[256], prog[256];
	pid_t checker;
	ssize_t len;
	int fd;

	if (argc != 2)
		return 2;
	snprintf(prog, sizeof(prog), "%s/svc_threads", argv[1]);
	snprintf(conf, sizeof(conf), "%s/svc_threads.conf", argv[1]);
	alarm(280);
	if ((fd = open(OUT, O_WRONLY | O_CREAT | O_TRUNC, 0666)) < 0) {
		printf("FAIL: open %s (errno %d)\n", OUT, errno);
		return 1;
	}
	close(fd);
	if (pipe(hold) != 0 || pipe(go) != 0) {
		printf("FAIL: pipe (errno %d)\n", errno);
		return 1;
	}

	/* The checker waits until the slots are full. */
	if ((checker = fork()) == 0) {
		close(go[1]);
		if (read(go[0], &c, 1) != 1)
			_exit(1);
		execlp("minix-service", "minix-service", "up", prog,
		    "-args", OUT " 16", "-config", conf, (char *)NULL);
		_exit(127);
	}
	close(go[0]);

	for (n = 0; n < MAXPROCS; n++) {
		if ((pids[n] = fork()) < 0)
			break;
		if (pids[n] == 0) {
			close(hold[1]);
			(void)read(hold[0], &c, 1);
			_exit(0);
		}
	}
	if (n == MAXPROCS || errno != EAGAIN) {
		printf("FAIL: fork %d gave errno %d, not EAGAIN\n", n + 1,
		    errno);
		failures++;
	}

	/* The slots are full: start the service. */
	(void)write(go[1], "g", 1);
	if (waitpid(checker, &status, 0) != checker || !WIFEXITED(status) ||
	    WEXITSTATUS(status) != 0) {
		printf("FAIL: minix-service up with all slots of root in use "
		    "(status 0x%x)\n", status);
		failures++;
	} else {
		/* The service writes its result after the start. */
		for (i = 0, len = 0; i < 100 && len <= 0; i++) {
			if ((fd = open(OUT, O_RDONLY)) >= 0) {
				len = read(fd, buf, sizeof(buf) - 1);
				close(fd);
			}
			if (len <= 0)
				usleep(100000);
		}
		buf[len > 0 ? len : 0] = '\0';
		if (strncmp(buf, "ok", 2) != 0) {
			printf("FAIL: the service with all slots of root in "
			    "use: %s\n", len > 0 ? buf : "no result");
			failures++;
		}
	}

	/* The end of the pipe ends all children. */
	close(hold[1]);
	for (i = 0; i < n; i++)
		(void)waitpid(pids[i], &status, 0);
	(void)system("minix-service down svc_threads");

	if (failures == 0)
		printf("procs_full: %d processes of root, then a service with "
		    "16 threads\n", n);
	return failures ? 1 : 0;
}
