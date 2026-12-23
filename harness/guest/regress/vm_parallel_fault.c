/*
 * Page faults of 4 processes at the same time: 'vm_parallel_fault MB [RATIO]'.
 *
 * Each process writes a pattern of its number to each page of its memory, forks,
 * and the child writes a different pattern to the same pages. The child and the
 * parent then read their patterns again. VM with threads (boot option vm_threads)
 * handles these page faults in shared mode. If the free pages, the slabs or the
 * reference counts have no lock, two processes get the same page, or a page does
 * not come back: the program compares the free memory before and after.
 *
 * With RATIO, the program also measures the time in which 1 process, and then 4
 * processes, each touch new memory. 4 processes on 4 CPUs must take at most RATIO
 * times as long as 1 process. If VM handles one page fault at a time, they take
 * longer. With fewer CPUs, there is no measurement. The host can stop a CPU of the node at any time, thus each measurement is
 * short, and the best of many counts.
 */
#include <sys/mman.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#define PROCS		4
#define PAGE		4096
#define WORDS		(PAGE / sizeof(unsigned))
#define ROUNDS		4
#define TOUCH_PAGES	1024	/* pages that a measurement touches */
#define TIMES		100	/* measurements: the best one counts */
#define MAX_LOST	2048	/* pages that other processes can use */

static size_t pages;

static long
avail_pages(void)
{
	unsigned long pagesize, total, free, largest, cached;
	FILE *fp;
	int n;

	if ((fp = fopen("/proc/meminfo", "r")) == NULL)
		return -1;
	n = fscanf(fp, "%lu %lu %lu %lu %lu", &pagesize, &total, &free,
	    &largest, &cached);
	fclose(fp);
	return n == 5 ? (long)(free + cached) : -1;
}

static unsigned *
new_memory(void)
{
	void *p = mmap(NULL, pages * PAGE, PROT_READ | PROT_WRITE,
	    MAP_ANON | MAP_PRIVATE, -1, 0);

	if (p == MAP_FAILED) {
		printf("FAIL: no memory\n");
		exit(1);
	}
	return p;
}

static void
fill(unsigned *p, unsigned seed)
{
	size_t i, k;

	for (i = 0; i < pages; i++)
		for (k = 0; k < WORDS; k += 64)
			p[i * WORDS + k] = seed + i;
}

static int
check(const unsigned *p, unsigned seed, const char *who)
{
	size_t i, k;
	unsigned want;

	for (i = 0; i < pages; i++)
		for (k = 0; k < WORDS; k++) {
			want = k % 64 == 0 ? seed + i : 0;
			if (p[i * WORDS + k] != want) {
				printf("FAIL: %s: page %lu word %lu has 0x%x, "
				    "not 0x%x\n", who, (unsigned long)i,
				    (unsigned long)k, p[i * WORDS + k], want);
				return 1;
			}
		}
	return 0;
}

static int
patterns(int nr)
{
	unsigned *p, seed;
	int round, status, r = 0;
	pid_t pid;

	for (round = 0; round < ROUNDS && r == 0; round++) {
		seed = (nr * 2 + 1) << 24;
		p = new_memory();
		fill(p, seed);
		if ((pid = fork()) == -1) {
			printf("FAIL: fork\n");
			return 1;
		}
		if (pid == 0) {
			fill(p, seed + (1 << 24));
			r = check(p, seed + (1 << 24), "child");
			fflush(stdout);
			_exit(r);
		}
		fill(p, seed);
		if (waitpid(pid, &status, 0) != pid || status != 0)
			r = 1;
		r |= check(p, seed, "parent");
		munmap(p, pages * PAGE);
	}
	return r;
}

static double
now(void)
{
	struct timeval tv;

	gettimeofday(&tv, NULL);
	return tv.tv_sec + tv.tv_usec / 1e6;
}

/* The longest time in which one of 'procs' processes touches its memory. */
static double
touch_time(int procs)
{
	int ready[2], go[2], out[2], i, n;
	double t, most = 0;
	char c = 0;

	if (pipe(ready) || pipe(go) || pipe(out))
		exit(1);
	for (n = 0; n < procs; n++)
		if (fork() == 0) {
			volatile unsigned *p = new_memory();
			size_t k;

			close(go[1]);
			(void)write(ready[1], &c, 1);
			(void)read(go[0], &c, 1);	/* the end of file */
			t = now();
			for (k = 0; k < TOUCH_PAGES; k++)
				p[k * WORDS] = 1;
			t = now() - t;
			(void)write(out[1], &t, sizeof(t));
			_exit(0);
		}
	for (i = 0; i < procs; i++)
		(void)read(ready[0], &c, 1);
	close(go[1]);
	for (i = 0; i < procs; i++) {
		if (read(out[0], &t, sizeof(t)) != sizeof(t))
			exit(1);
		if (t > most)
			most = t;
	}
	while (wait(NULL) > 0)
		;
	close(ready[0]); close(ready[1]); close(go[0]);
	close(out[0]); close(out[1]);
	return most;
}

int
main(int argc, char **argv)
{
	double ratio, t, one = 1e9, four = 1e9;
	long before, after;
	int i, status, r = 0;

	setvbuf(stdout, NULL, _IOLBF, 0);
	pages = (argc > 1 ? atoi(argv[1]) : 32) * (1024 * 1024 / PAGE);
	ratio = argc > 2 ? atof(argv[2]) : 0;
	if (ratio != 0 && sysconf(_SC_NPROCESSORS_ONLN) < PROCS) {
		printf("fewer than %d CPUs: no measurement\n", PROCS);
		ratio = 0;
	}
	alarm(100);

	before = avail_pages();
	for (i = 0; i < PROCS; i++)
		if (fork() == 0)
			exit(patterns(i + 1));
	while (wait(&status) > 0)
		if (status != 0)
			r = 1;
	after = avail_pages();
	if (before < 0 || after < 0 || before - after > MAX_LOST) {
		printf("FAIL: %ld free pages before, %ld after\n", before, after);
		r = 1;
	}

	for (i = 0; i < TIMES; i++) {
		if ((t = touch_time(1)) < one)
			one = t;
		if ((t = touch_time(PROCS)) < four)
			four = t;
	}
	printf("us for each page fault: %.2f with 1 process, %.2f with %d\n",
	    one / TOUCH_PAGES * 1e6, four / TOUCH_PAGES * 1e6, PROCS);
	if (ratio > 0 && four > ratio * one) {
		printf("FAIL: %d processes take %.1f times as long as 1\n",
		    PROCS, four / one);
		r = 1;
	}
	printf("%s: page faults of %d processes\n", r ? "FAIL" : "ok", PROCS);
	return r;
}
