/*
 * Make N system calls, for a measurement of their cost on the host.
 * Usage: syscalls N [mib]
 *
 * The calls are getpid(2). A thread of PM answers it on the CPU of the caller.
 * With 'mib', the calls are sysctl(3) calls to MIB, a server with one thread:
 * most of its callers are on other CPUs.
 */
#include <sys/param.h>
#include <sys/sysctl.h>

#include <stdlib.h>
#include <unistd.h>

int
main(int argc, char **argv)
{
	int name[2] = { CTL_KERN, KERN_OSREV }, rev;
	size_t len;
	long i, n;

	n = argc > 1 ? atol(argv[1]) : 0;
	for (i = 0; i < n; i++) {
		if (argc > 2) {
			len = sizeof(rev);
			if (sysctl(name, 2, &rev, &len, NULL, 0) != 0)
				return 1;
		} else
			(void)getpid();
	}
	return 0;
}
