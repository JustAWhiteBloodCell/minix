/*
 * The kernel log of a system service as the console of the shim (see
 * fbsdkpi_log_kernel() in fbsdkpi.h).
 */
#include <minix/drivers.h>
#include <stdint.h>

#include "fbsdkpi_host.h"
#include "include/fbsdkpi.h"

/* The kernel takes at most DIAG_BUFSIZE bytes in one call. */
static void
kernel_log(const char *buf, unsigned long len)
{
	unsigned long part;

	while (len > 0) {
		part = len < DIAG_BUFSIZE ? len : DIAG_BUFSIZE;
		if (sys_diagctl_diag((char *)(uintptr_t)buf, (int)part) != OK)
			return;
		buf += part;
		len -= part;
	}
}

void
fbsdkpi_log_kernel(void)
{

	fbsdkpi_host_log = kernel_log;
}
