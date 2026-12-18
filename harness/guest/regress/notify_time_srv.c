/*
 * Test service: the time stamp of a notification must not be before the
 * tick that getticks(3) gave earlier.
 *
 * getticks(3) gives the tick from the time page of the kernel. The kernel
 * puts a time stamp in each notification. A service that keeps a tick from
 * getticks(3) and compares it with the time stamp of a later notification
 * (for example, RS with its clock alarm) subtracts the two ticks. clock_t
 * is unsigned: a time stamp before the tick gives a very large difference.
 *
 * The service sets an alarm of one tick and waits until the alarm is
 * pending. Then it gets a tick and receives the alarm, and compares the
 * time stamp of the alarm with the tick, many times. It writes the result to the
 * file in its first argument.
 */
#include <minix/drivers.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define ROUNDS	500

static int sef_cb_init(int type, sef_init_info_t *info)
{
	return OK;
}

int main(int argc, char **argv)
{
	message m;
	clock_t before, worst;
	char result[128];
	int i, status, early, fd;

	sef_setcb_init_fresh(sef_cb_init);
	sef_startup();

	early = 0;
	worst = 0;
	for (i = 0; i < ROUNDS; i++) {
		before = getticks();
		if (sys_setalarm(1, 0) != OK)
			break;
		/* Do not receive until the alarm is pending: then the kernel
		 * makes the notification when the service receives it, as
		 * for RS while it does a request. */
		while (getticks() - before < 3)
			;
		before = getticks();
		do {
			if (sef_receive_status(ANY, &m, &status) != OK)
				break;
		} while (!is_ipc_notify(status) || m.m_source != CLOCK);
		if (m.m_notify.timestamp < before) {
			early++;
			if (before - m.m_notify.timestamp > worst)
				worst = before - m.m_notify.timestamp;
		}
	}

	if (i < ROUNDS)
		snprintf(result, sizeof(result), "FAIL sys_setalarm\n");
	else if (early != 0)
		snprintf(result, sizeof(result), "FAIL %d of %d time stamps are "
		    "before the tick of getticks (up to %u ticks)\n", early,
		    ROUNDS, (unsigned) worst);
	else
		snprintf(result, sizeof(result), "ok\n");

	if (argc >= 2 && (fd = open(argv[1], O_WRONLY | O_TRUNC)) >= 0) {
		write(fd, result, strlen(result));
		close(fd);
	}

	for (;;)
		sef_receive_status(ANY, &m, &status);
}
