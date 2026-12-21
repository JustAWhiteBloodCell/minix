/*
 * Check that poll(2) on the master side of a pseudo-terminal reports
 * POLLIN only when the master has data: a read without blocking after the
 * poll must get data.
 *
 * Root cause of the issue: the threads of VFS receive on different CPUs.
 * The pty driver sends an asynchronous select reply for an earlier poll
 * (CDEV_SEL2_REPLY) and then the reply to a new select request
 * (CDEV_SEL1_REPLY). Two threads of VFS received the two messages, and the
 * thread with the later message could take the VFS lock first. Then the
 * old reply came after the read of the data, and VFS gave it to the next
 * poll: the poll reported POLLIN, and a read blocked until the next output.
 * VFS must handle the messages in the order in which the kernel gave them
 * (IPC_STATUS_SEQ()).
 *
 * A second cause gives the same symptom: a thread of VFS with a later
 * message waited for its turn only 2 ms. A thread with an earlier message
 * that its CPU did not run for longer (a virtual CPU on a busy host) then
 * took its ticket after the later message. On 4 CPUs with a host load
 * average of 15, 6 of 8 runs failed. The wait has no short limit.
 *
 * The parent polls the master with a short time-out, and reads without
 * blocking when the poll reports POLLIN. The program writes a FAIL line if
 * a read after POLLIN gets no data (EAGAIN). The data comes from a child,
 * which writes one byte to the slave side at short random intervals. With
 * "echo", the parent writes a line to the master after each fourth poll,
 * the child reads the slave, and the data is the echo of the terminal: then
 * the pty driver gets write, read and select requests in turn, and sends
 * many select replies.
 *
 * Usage: pty_poll_ready [seconds [echo]]
 */
#include <sys/types.h>
#include <sys/wait.h>

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>
#include <util.h>

int
main(int argc, char *argv[])
{
	int master, slave, seconds, r, status;
	unsigned long polls = 0, ready = 0, empty = 0, bytes = 0;
	struct pollfd pfd;
	char buf[256];
	time_t end;
	pid_t pid;

	seconds = argc > 1 ? atoi(argv[1]) : 10;
	if (openpty(&master, &slave, NULL, NULL, NULL) == -1) {
		perror("openpty");
		return 1;
	}
	pid = fork();
	if (pid == -1) {
		perror("fork");
		return 1;
	}
	if (pid == 0) {
		close(master);
		srandom((unsigned)getpid());
		alarm(seconds + 5);
		if (argc > 2) {
			/* Read the input of the master: the terminal
			 * echoes it.
			 */
			while (read(slave, buf, sizeof(buf)) > 0)
				;
			_exit(0);
		}
		for (;;) {
			if (write(slave, "x", 1) != 1)
				_exit(0);
			usleep((useconds_t)(random() % 2000));
		}
	}
	close(slave);
	if (fcntl(master, F_SETFL, O_NONBLOCK) == -1) {
		perror("fcntl");
		return 1;
	}
	alarm(seconds + 10);
	pfd.fd = master;
	pfd.events = POLLIN;
	end = time(NULL) + seconds;
	while (time(NULL) < end) {
		if (argc > 2 && polls % 4 == 0)
			(void)write(master, "y\n", 2);
		polls++;
		r = poll(&pfd, 1, 1);
		if (r <= 0 || !(pfd.revents & POLLIN))
			continue;
		ready++;
		r = read(master, buf, sizeof(buf));
		if (r > 0)
			bytes += (unsigned long)r;
		else if (r == -1 && errno == EAGAIN)
			empty++;
	}
	kill(pid, SIGKILL);
	waitpid(pid, &status, 0);
	if (empty != 0)
		printf("FAIL: %lu of %lu polls with POLLIN had no data "
		    "(%lu polls, %lu bytes)\n", empty, ready, polls, bytes);
	else
		printf("ok: %lu polls with POLLIN had data (%lu polls, "
		    "%lu bytes)\n", ready, polls, bytes);
	return empty != 0;
}
