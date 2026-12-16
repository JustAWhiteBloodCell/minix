/*
 * Make many system calls while many interrupts come.
 *
 * The kernel returns from a system call with SYSEXIT or SYSRET. Before that
 * instruction, interrupts must stay disabled. If an interrupt comes in the
 * kernel just before the return, the kernel handles it as an interrupt of
 * the idle loop: it takes the big kernel lock and preempts the current
 * process, and with SYSRET it puts the interrupt frame on the user stack.
 *
 * The kernel panics when it gets an interrupt in kernel mode outside
 * halt_cpu(). This program makes that case probable: one process makes
 * system calls without a stop, and a second process reads the disk, which
 * causes many interrupts.
 *
 * Usage: kint_window SECONDS DEVICE
 */
#include <sys/wait.h>
#include <err.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

#define BLOCK	4096
#define SPAN	(64 * 1024 * 1024)	/* bytes of the device to read */

static void
read_disk(const char *device)
{
	static char buf[BLOCK];
	off_t pos;
	int fd;

	if ((fd = open(device, O_RDONLY)) < 0)
		err(1, "open %s", device);
	for (;;) {
		for (pos = 0; pos < SPAN; pos += BLOCK) {
			if (pread(fd, buf, BLOCK, pos) != BLOCK)
				err(1, "read %s", device);
		}
	}
}

int
main(int argc, char **argv)
{
	unsigned long calls = 0;
	time_t end;
	pid_t reader;
	int status;

	if (argc != 3)
		errx(1, "usage: kint_window SECONDS DEVICE");

	if ((reader = fork()) < 0)
		err(1, "fork");
	if (reader == 0)
		read_disk(argv[2]);

	end = time(NULL) + atoi(argv[1]);
	while (time(NULL) < end) {
		int i;

		for (i = 0; i < 10000; i++)
			(void) getppid();
		calls += 10000;
	}

	kill(reader, SIGKILL);
	if (waitpid(reader, &status, 0) != reader)
		err(1, "waitpid");
	if (!WIFSIGNALED(status) || WTERMSIG(status) != SIGKILL) {
		printf("FAIL the disk reader stopped: status 0x%x\n", status);
		return 1;
	}
	printf("ok %lu system calls\n", calls);
	return 0;
}
