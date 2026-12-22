/*
 * Check that dhcpcd(8) continues correctly after the service of the local
 * sockets ("uds") stops and starts again.
 *
 * dhcpcd listens on /var/run/dhcpcd.unpriv.sock. When uds stops, a socket of
 * it is ready for select(2) all the time, and accept(2) fails with EIO.
 *
 * Root cause of an issue: dhcpcd ignored the error of accept(2) and called
 * select(2) again at once, forever. It used most of a CPU, and other programs
 * were slow (for example the check sched_spread, after the checks uds_exit).
 * Also, no program could connect to dhcpcd.
 *
 * The program stops uds for DOWN_TIME seconds and starts it again. Then a
 * connect to the socket must succeed in CONNECT_TIME seconds, and dhcpcd must
 * use at most MAX_SHARE of a CPU. dhcpcd_socket.sh starts syslogd again: it
 * loses its sockets too.
 *
 * Usage: dhcpcd_socket
 */
#include <sys/socket.h>
#include <sys/un.h>
#include <err.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define SOCKET		"/var/run/dhcpcd.unpriv.sock"
#define PIDFILE		"/var/run/dhcpcd.pid"
#define DOWN_TIME	3
#define CONNECT_TIME	10
#define MEASURE		3
#define MAX_SHARE	0.05
#define TIME_LIMIT	60

/* The user and system time of a process in ticks (/proc/PID/psinfo). */
static long
cpu_ticks(int pid)
{
	char path[64], buf[256];
	unsigned long utime, stime;
	int fd, n;

	snprintf(path, sizeof(path), "/proc/%d/psinfo", pid);
	if ((fd = open(path, O_RDONLY)) < 0)
		err(1, "%s", path);
	n = read(fd, buf, sizeof(buf) - 1);
	close(fd);
	if (n <= 0)
		errx(1, "%s: no data", path);
	buf[n] = '\0';
	if (sscanf(buf, "%*d %*c %*d %*s %*c %*d %*d %lu %lu", &utime,
	    &stime) != 2)
		errx(1, "%s: bad format", path);
	return (long)(utime + stime);
}

static int
can_connect(void)
{
	struct sockaddr_un sun;
	int fd, ok;

	if ((fd = socket(AF_LOCAL, SOCK_STREAM, 0)) < 0)
		return 0;
	memset(&sun, 0, sizeof(sun));
	sun.sun_family = AF_LOCAL;
	strlcpy(sun.sun_path, SOCKET, sizeof(sun.sun_path));
	ok = connect(fd, (struct sockaddr *)&sun, sizeof(sun)) == 0;
	close(fd);
	return ok;
}

/* Wait until a connect succeeds. Return the time in ms, or -1. */
static int
wait_connect(void)
{
	int i;

	for (i = 0; i < CONNECT_TIME * 10; i++) {
		if (can_connect())
			return i * 100;
		usleep(100000);
	}
	return -1;
}

int
main(void)
{
	FILE *fp;
	long t0;
	double share;
	int pid, i, before, after, failures = 0;

	(void)alarm(TIME_LIMIT);
	if ((fp = fopen(PIDFILE, "r")) == NULL || fscanf(fp, "%d", &pid) != 1)
		errx(1, "dhcpcd does not run");
	fclose(fp);
	/* A check before this one can have stopped uds a moment ago. */
	if ((before = wait_connect()) < 0) {
		printf("FAIL: no connection to %s in %d s before the check\n",
		    SOCKET, CONNECT_TIME);
		return 1;
	}

	if (system("minix-service down uds") != 0)
		errx(1, "cannot stop uds");
	sleep(DOWN_TIME);
	for (i = 0; system("minix-service up /service/uds") != 0; i++) {
		if (i == 20)
			errx(1, "cannot start uds");
		usleep(200000);
	}

	if ((after = wait_connect()) < 0) {
		printf("FAIL: no connection to dhcpcd %d s after the start of "
		    "uds\n", CONNECT_TIME);
		failures++;
	}

	t0 = cpu_ticks(pid);
	sleep(MEASURE);
	share = (double)(cpu_ticks(pid) - t0) /
	    (sysconf(_SC_CLK_TCK) * MEASURE);
	if (share > MAX_SHARE) {
		printf("FAIL: dhcpcd uses %.2f of a CPU (at most %.2f)\n",
		    share, MAX_SHARE);
		failures++;
	}
	if (failures == 0)
		printf("ok: dhcpcd listens (%d ms before, %d ms after the "
		    "restart of uds) and uses %.2f of a CPU\n", before, after,
		    share);
	return failures != 0;
}
