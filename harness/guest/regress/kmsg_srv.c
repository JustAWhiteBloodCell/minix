/*
 * A test service that writes two kernel messages, for the check of the
 * line ends of the kernel messages on the console (_kmess_crlf() in
 * harness/mxh/suites.py).
 *
 * Root cause: TTY wrote the kernel messages with the output modes of the
 * console terminal. getty clears OPOST while it waits for a login name.
 * Then a kernel message got no carriage return before its line feed, and
 * each line started below the end of the line before.
 *
 * The service gives "kmsg: MARK line 1" and "kmsg: MARK line 2" to the
 * kernel log (sys_diagctl_diag()), with MARK from its first argument, and
 * waits for SIGTERM.
 */
#include <minix/drivers.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void sef_cb_signal(int signo)
{
	if (signo == SIGTERM)
		exit(0);
}

int main(int argc, char **argv)
{
	message m;
	char line[80];
	int i, status;

	env_setargs(argc, argv);
	sef_setcb_signal_handler(sef_cb_signal);
	sef_startup();
	for (i = 1; i <= 2; i++) {
		snprintf(line, sizeof(line), "kmsg: %s line %d\n",
		    argc > 1 ? argv[1] : "", i);
		sys_diagctl_diag(line, (int)strlen(line));
	}
	for (;;)
		sef_receive_status(ANY, &m, &status);
}
