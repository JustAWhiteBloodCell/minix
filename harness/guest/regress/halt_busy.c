/*
 * Keep VFS busy at the time of a halt: 'halt_busy N' starts N processes that
 * open, read, stat and close files without an end, and goes to the background.
 * The halt suite (harness/mxh/suites.py) starts it and then stops the system.
 *
 * Root cause of the failure that the suite finds: for a reboot, PM kills all
 * processes and then tells VFS to close all files. VFS did this in the context of
 * each process, and stopped with "worker_set_proc: target process not idle" if a
 * worker thread had just got work for that process, for example its exit.
 */
#include <sys/stat.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

static void
busy(int pause_us)
{
	struct stat st;
	char buf[16];
	int fd;

	for (;;) {
		if ((fd = open("/etc/passwd", O_RDONLY)) >= 0) {
			(void)read(fd, buf, sizeof(buf));
			close(fd);
		}
		(void)stat("/usr/bin/vi", &st);
		if (pause_us > 0)
			usleep(pause_us);
	}
}

int
main(int argc, char **argv)
{
	int i, n = argc > 1 ? atoi(argv[1]) : 40;

	signal(SIGHUP, SIG_IGN);
	signal(SIGTERM, SIG_IGN);
	switch (fork()) {
	case -1:
		perror("fork");
		return 1;
	case 0:
		break;
	default:
		return 0;
	}
	setsid();
	for (i = 0; i < n; i++)
		if (fork() == 0)
			busy(i % 2 ? 1000 : 0);
	for (;;)
		pause();
}
