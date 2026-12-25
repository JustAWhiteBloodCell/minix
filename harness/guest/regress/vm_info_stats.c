/*
 * Check that the memory statistics of VM (vm_info_stats(), VMIW_STATS) are
 * fast. The buffer cache of the UFS service asks for them for each new
 * buffer (fbsdvfs_host_mem_low()).
 *
 * Root cause: VM counted the free pages bit by bit over all the memory for
 * each request. The time grew with the size of the memory, and VM used half
 * a CPU while a program wrote a file on UFS: with 3.5 GB of memory, UFS wrote
 * 3.6 MB/s, with 1 GB 46 MB/s.
 *
 * The program asks 5000 times. That must take less than 1 second (each
 * request took 2 ms with 3.5 GB of memory, approximately 0.6 ms with 1 GB).
 * The free pages must also agree with the total and the largest free range.
 */
#include <minix/syslib.h>
#include <minix/vm.h>

#include <stdio.h>
#include <time.h>

#define CALLS	5000

int
main(void)
{
	struct vm_stats_info vsi;
	struct timespec t0, t1;
	long ms;
	int i, failures = 0;

	clock_gettime(CLOCK_MONOTONIC, &t0);
	for (i = 0; i < CALLS; i++) {
		if (vm_info_stats(&vsi) != 0) {
			printf("FAIL: vm_info_stats failed\n");
			return 1;
		}
	}
	clock_gettime(CLOCK_MONOTONIC, &t1);
	ms = (long)(t1.tv_sec - t0.tv_sec) * 1000 +
	    (t1.tv_nsec - t0.tv_nsec) / 1000000;

	if (ms >= 1000) {
		printf("FAIL: %d requests of the memory statistics took %ld ms\n",
		    CALLS, ms);
		failures++;
	}
	if (vsi.vsi_free == 0 || vsi.vsi_free > vsi.vsi_total ||
	    vsi.vsi_largest == 0 || vsi.vsi_largest > vsi.vsi_free) {
		printf("FAIL: total %lu, free %lu, largest range %lu pages\n",
		    (unsigned long)vsi.vsi_total, (unsigned long)vsi.vsi_free,
		    (unsigned long)vsi.vsi_largest);
		failures++;
	}
	if (failures == 0)
		printf("PASS: %d requests in %ld ms; %lu of %lu pages free\n",
		    CALLS, ms, (unsigned long)vsi.vsi_free,
		    (unsigned long)vsi.vsi_total);
	return failures != 0;
}
