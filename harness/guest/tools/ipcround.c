/*
 * Measure the cost of IPC with the time stamp counter.
 * Usage: ipcround N
 *
 * The tool prints the median number of cycles of these operations, each
 * measured N times in blocks of 1000, the kernel entries of each operation
 * (the acquisitions of the big kernel lock, sysctl minix.bkl), and the
 * cycles that the kernel ran with the lock for each operation:
 *   getpid   a SENDREC to PM and the reply (one round trip)
 *   fcntl    fcntl(F_GETFD): a SENDREC to VFS and the reply
 *   refused  a SENDREC that the kernel refuses at once (one kernel entry
 *            and exit, no IPC)
 */
#include <sys/param.h>
#include <sys/sysctl.h>
#include <minix/endpoint.h>
#include <minix/ipc.h>
#include <minix/sysctl.h>

#include <err.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define BLOCK	1000
#define MAX_CPUS	64

static inline uint64_t
rdtsc(void)
{
	uint32_t lo, hi;

	__asm__ __volatile__("lfence; rdtsc" : "=a"(lo), "=d"(hi));
	return ((uint64_t)hi << 32) | lo;
}

static int
cmp(const void *a, const void *b)
{
	uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;

	return x < y ? -1 : x > y;
}

/* The kernel entries and the kernel cycles of all CPUs until now. */
static void
kernel_counters(uint64_t *entries, uint64_t *cycles)
{
	struct minix_bkl bkl[MAX_CPUS];
	int mib[2] = { CTL_MINIX, MINIX_BKL };
	size_t len = sizeof(bkl), i;

	if (sysctl(mib, 2, bkl, &len, NULL, 0) != 0)
		err(1, "sysctl minix.bkl");
	*entries = *cycles = 0;
	for (i = 0; i < len / sizeof(bkl[0]); i++) {
		*entries += bkl[i].mb_acquires;
		*cycles += bkl[i].mb_kernel_cycles;
	}
}

static void
op_getpid(void)
{
	(void)getpid();
}

static void
op_fcntl(void)
{
	(void)fcntl(0, F_GETFD);
}

static void
op_refused(void)
{
	message m;

	memset(&m, 0, sizeof(m));
	(void)ipc_sendrec(ANY, &m);
}

static void
measure(const char *name, void (*op)(void), long n)
{
	long blocks = n / BLOCK, b, i;
	uint64_t *v, t0, e0, e1, k0, k1;

	if (blocks < 1)
		blocks = 1;
	if ((v = malloc(blocks * sizeof(*v))) == NULL) {
		perror("malloc");
		exit(1);
	}
	for (i = 0; i < BLOCK; i++)
		op();
	kernel_counters(&e0, &k0);
	for (b = 0; b < blocks; b++) {
		t0 = rdtsc();
		for (i = 0; i < BLOCK; i++)
			op();
		v[b] = (rdtsc() - t0) / BLOCK;
	}
	/* The sysctl call itself has kernel entries: they are a small part. */
	kernel_counters(&e1, &k1);
	qsort(v, blocks, sizeof(*v), cmp);
	printf("%-8s %6llu cycles (min %llu), %.2f kernel entries, "
	    "%.0f kernel cycles\n", name,
	    (unsigned long long)v[blocks / 2], (unsigned long long)v[0],
	    (double)(e1 - e0) / (blocks * BLOCK),
	    (double)(k1 - k0) / (blocks * BLOCK));
	free(v);
}

int
main(int argc, char **argv)
{
	long n = argc > 1 ? atol(argv[1]) : 200000;

	measure("getpid", op_getpid, n);
	measure("fcntl", op_fcntl, n);
	measure("refused", op_refused, n);
	return 0;
}
