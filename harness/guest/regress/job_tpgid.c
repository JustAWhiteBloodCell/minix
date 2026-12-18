/*
 * The kern.proc sysctl (MIB) gives each process with a controlling terminal
 * the foreground process group of that terminal (p_tpgid). ps(1) shows it
 * (TPGID) and marks the processes of the foreground group with "+".
 *
 * Root cause that the checks show: the terminal driver keeps the foreground
 * group, and MIB must know it. Without it, MIB gives the group of the
 * process. The driver tells PM the foreground group at each tcsetpgrp(3)
 * (srv_set_foreground), PM keeps it in the slot of the session leader, and
 * MIB reads it from the process table of PM.
 *
 * The program makes a session on a pseudo terminal (forkpty). The session
 * leader puts a child in a new group and makes that group the foreground
 * group. Then p_tpgid of the leader and of the child must be the group of
 * the child. After the leader makes its own group the foreground group
 * again, p_tpgid must be the group of the leader.
 */
#include <sys/param.h>
#include <sys/sysctl.h>
#include <sys/wait.h>

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>
#include <util.h>

static pid_t
tpgid(pid_t pid)
{
	int mib[6] = { CTL_KERN, KERN_PROC2, KERN_PROC_PID, 0,
	    sizeof(struct kinfo_proc2), 1 };
	struct kinfo_proc2 kp;
	size_t len = sizeof(kp);

	mib[3] = pid;
	if (sysctl(mib, 6, &kp, &len, NULL, 0) != 0 || len != sizeof(kp))
		return -2;
	return kp.p_tpgid;
}

/* The session leader on the pseudo terminal. Status 0 if all checks pass. */
static int
leader(void)
{
	pid_t child, t1, t2, t3;
	int ready[2], go[2], status;
	char c;

	signal(SIGTTOU, SIG_IGN);
	pipe(ready);
	pipe(go);
	if ((child = fork()) == 0) {
		setpgid(0, 0);
		write(ready[1], "r", 1);
		read(go[0], &c, 1);
		_exit(0);
	}
	setpgid(child, child);
	read(ready[0], &c, 1);

	/* MIB copies the process tables at most once per clock tick. */
	if (tcsetpgrp(0, child) != 0)
		return 10;
	usleep(100000);
	t1 = tpgid(getpid());
	t2 = tpgid(child);
	if (tcsetpgrp(0, getpgrp()) != 0)
		return 11;
	usleep(100000);
	t3 = tpgid(getpid());

	write(go[1], "g", 1);
	waitpid(child, &status, 0);

	printf("leader %d child %d: tpgid %d %d, then %d\n", (int)getpid(),
	    (int)child, (int)t1, (int)t2, (int)t3);
	if (t1 != child)
		return 1;
	if (t2 != child)
		return 2;
	if (t3 != getpgrp())
		return 3;
	return 0;
}

int
main(void)
{
	pid_t pid;
	int master, status;
	char buf[256];
	ssize_t n;

	alarm(30);
	if ((pid = forkpty(&master, NULL, NULL, NULL)) == 0) {
		struct termios t;

		tcgetattr(0, &t);
		cfmakeraw(&t);
		tcsetattr(0, TCSANOW, &t);
		_exit(leader());
	}
	if (pid < 0) {
		perror("forkpty");
		return 1;
	}
	while ((n = read(master, buf, sizeof(buf) - 1)) > 0) {
		buf[n] = '\0';
		fputs(buf, stdout);
	}
	waitpid(pid, &status, 0);
	if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
		printf("FAIL: p_tpgid is not the foreground group (check %d)\n",
		    WIFEXITED(status) ? WEXITSTATUS(status) : -1);
		return 1;
	}
	printf("ok: p_tpgid is the foreground group of the terminal\n");
	return 0;
}
