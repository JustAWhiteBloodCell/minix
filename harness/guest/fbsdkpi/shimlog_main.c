/*
 * A system service that writes one line through printf(9) of the FreeBSD
 * driver shim. shimlog.sh starts it with RS, and looks for the line in the
 * kernel log (/var/log/messages).
 *
 * Root cause: the shim wrote its console output (printf(9),
 * device_printf(9), the message of a panic) only to stderr. RS starts a
 * system service with no open file descriptors, thus all output of a
 * driver service was lost: on a computer with an Intel GPU, i915 stopped
 * with no message.
 */
#include <minix/drivers.h>
#include <stdio.h>

#include <fbsdkpi/fbsdkpi.h>

/* printf(9) of the shim (fbsdkpi_rename.h). */
int fbsd_printf(const char *fmt, ...);

int
main(int argc, char **argv)
{
	message m;
	int status;

	sef_startup();
	fbsdkpi_log_kernel();
	fbsdkpi_init();
	fbsd_printf("shimlog: %s\n", argc > 1 ? argv[1] : "no argument");
	for (;;)
		sef_receive_status(ANY, &m, &status);
}
