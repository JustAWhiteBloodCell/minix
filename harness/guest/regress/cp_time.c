/*
 * kern.cp_time gives the clock ticks of each CPU that the kernel runs on.
 *
 * MIB asks the kernel for the ticks of each CPU with sys_getcputicks(). A
 * CPU that is not there has no clock: the kernel must refuse it with
 * EINVAL. The check asks for the CPU after the last one (hw.ncpu), then for
 * the sum and for the array of all CPUs.
 */
#include <sys/param.h>
#include <sys/sched.h>
#include <sys/sysctl.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

int
main(void)
{
	uint64_t ticks[CPUSTATES], all[MAXCPUS + 1][CPUSTATES];
	int mib[3] = { CTL_KERN, KERN_CP_TIME, 0 };
	int hw[2] = { CTL_HW, HW_NCPU };
	int ncpu, failures = 0;
	size_t len;

	len = sizeof(ncpu);
	if (sysctl(hw, 2, &ncpu, &len, NULL, 0) != 0) {
		perror("hw.ncpu");
		return 2;
	}

	mib[2] = ncpu;
	len = sizeof(ticks);
	if (sysctl(mib, 3, ticks, &len, NULL, 0) == 0 || errno != EINVAL) {
		printf("FAIL: kern.cp_time.%d (no such CPU) gave %s\n", ncpu,
		    strerror(errno));
		failures++;
	}

	len = sizeof(ticks);
	if (sysctl(mib, 2, ticks, &len, NULL, 0) != 0) {
		printf("FAIL: kern.cp_time (sum): %s\n", strerror(errno));
		failures++;
	}

	len = sizeof(all);
	if (sysctl(mib, 2, all, &len, NULL, 0) != 0) {
		printf("FAIL: kern.cp_time (array): %s\n", strerror(errno));
		failures++;
	} else if (len != ncpu * sizeof(ticks)) {
		printf("FAIL: kern.cp_time (array) has %zu bytes, not %zu\n",
		    len, ncpu * sizeof(ticks));
		failures++;
	}

	printf("%d CPUs: %s\n", ncpu, failures ? "FAIL" : "PASS");
	return failures != 0;
}
