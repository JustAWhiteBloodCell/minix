/*
 * A service ends while the MIB service waits for its reply to a sysctl.
 * svc_end.sh starts svc_end_srv with a recovery script, then runs this
 * program. The comment at the top of svc_end_srv.c gives the root cause.
 *
 * The program does not start other programs after the service ends: each
 * new program does a sysctl when it starts, and waits for ever if the fault
 * is present.
 */
#include <sys/types.h>
#include <sys/sysctl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

static int
wait_for(const char *path, int present, int seconds)
{
	struct stat st;
	int i;

	for (i = 0; i < seconds * 10; i++) {
		if ((stat(path, &st) == 0) == present)
			return 1;
		usleep(100000);
	}
	return 0;
}

static int
wait_child(pid_t pid, int seconds, int *status)
{
	int i;

	for (i = 0; i < seconds * 10; i++) {
		if (waitpid(pid, status, WNOHANG) == pid)
			return 1;
		usleep(100000);
	}
	return 0;
}

int
main(int argc, char **argv)
{
	int v, status, r = 0;
	size_t len;
	pid_t pid;

	if (argc != 2) {
		fprintf(stderr, "usage: svc_end MARKFILE\n");
		return 2;
	}
	alarm(60);

	len = sizeof(v);
	if (sysctlbyname("minix.svcend.alive", &v, &len, NULL, 0) != 0 ||
	    v != 1) {
		printf("FAIL: minix.svcend.alive does not give 1\n");
		return 1;
	}

	/* The first allocation of the service occurs in a call of MIB. */
	if ((pid = fork()) == 0) {
		alarm(30);
		len = sizeof(v);
		if (sysctlbyname("minix.svcend.pagesize", &v, &len, NULL,
		    0) != 0 || v != getpagesize())
			_exit(1);
		_exit(0);
	}
	if (!wait_child(pid, 10, &status) || status != 0) {
		printf("FAIL: the service does not give the page size in a "
		    "call of MIB (getpagesize() asks MIB)\n");
		return 1;
	}

	/* The read makes the service panic while MIB waits for its reply. */
	if ((pid = fork()) == 0) {
		alarm(30);
		len = sizeof(v);
		(void)sysctlbyname("minix.svcend.crash", &v, &len, NULL, 0);
		_exit(0);
	}

	if (!wait_for(argv[1], 1, 10)) {
		printf("FAIL: the recovery script did not run in 10 s (MIB "
		    "waits for the reply of the service that ended)\n");
		return 1;
	}
	if (!wait_for("/proc/service/svc_end_srv", 0, 10)) {
		printf("FAIL: the recovery script did not stop the service\n");
		r = 1;
	}
	if (waitpid(pid, NULL, 0) != pid) {
		printf("FAIL: the sysctl to the service did not end\n");
		r = 1;
	}
	len = sizeof(v);
	if (sysctlbyname("minix.svcend.alive", &v, &len, NULL, 0) == 0) {
		printf("FAIL: minix.svcend stays after the end of the "
		    "service\n");
		r = 1;
	}
	if (getpagesize() <= 0) {
		printf("FAIL: the page size sysctl does not work\n");
		r = 1;
	}
	if (r == 0)
		printf("ok: the recovery script ran and the sysctl tree is "
		    "clean\n");
	return r;
}
