/*
 * Check that the threads of a system service that the kernel schedules
 * have the priority of the service. The check reads the priority of each
 * thread named "vfs" (sysctl KERN_LWP, which lists all threads): VFS and its
 * worker threads must have the same priority.
 *
 * Root cause: VFS makes its threads while it starts, before RS gives the
 * kernel the scheduling of VFS (sys_schedctl() with SCHEDCTL_FLAG_KERNEL).
 * sys_fork() gives a thread the priority and the quantum of the process at
 * that time, thus the threads kept the priority of a user process. A
 * service of higher priority that waited for VFS (for example in
 * sched_yield()) then kept the worker from running for ever. When the
 * kernel takes the scheduling of a process, its threads that the kernel
 * schedules get the same priority and quantum.
 */
#include <sys/param.h>
#include <sys/sysctl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(void)
{
	int mib[5] = { CTL_KERN, KERN_LWP, -1, sizeof(struct kinfo_lwp), 0 };
	struct kinfo_lwp *l;
	size_t len, i, cnt;
	int n = 0, first = -1, fail = 0;

	if (sysctl(mib, 5, NULL, &len, NULL, 0) != 0) {
		printf("FAIL: sysctl KERN_LWP size\n");
		return 1;
	}
	if ((l = malloc(len)) == NULL) {
		printf("FAIL: malloc\n");
		return 1;
	}
	mib[4] = len / sizeof(struct kinfo_lwp);
	if (sysctl(mib, 5, l, &len, NULL, 0) != 0) {
		printf("FAIL: sysctl KERN_LWP\n");
		return 1;
	}
	cnt = len / sizeof(struct kinfo_lwp);
	for (i = 0; i < cnt; i++) {
		if (strcmp(l[i].l_name, "vfs") != 0)
			continue;
		n++;
		if (first == -1)
			first = l[i].l_priority;
		else if (l[i].l_priority != first) {
			printf("FAIL: vfs thread %d has priority %d, another "
			    "vfs thread has %d\n", l[i].l_lid,
			    l[i].l_priority, first);
			fail = 1;
		}
	}
	if (n < 2) {
		printf("FAIL: %d threads named vfs (VFS and its workers)\n",
		    n);
		return 1;
	}
	if (!fail)
		printf("PASS: VFS and its %d threads have priority %d\n",
		    n - 1, first);
	return fail;
}
