/*
 * Page faults of the threads of one process at the same time:
 * 'vm_space_race SECONDS'.
 *
 * Each of up to 3 threads (one for each CPU) writes a word of its own to the
 * same new page, at the same moment, on different CPUs. VM gets up to 3 page
 * faults for one page. The page must then have all the words. If two threads
 * of VM change the regions of one process at the same time, without the lock
 * of the space, each gives the process a page, and one page is lost with the
 * word that is in it.
 *
 * The threads do this on new memory, and on the pages that a child uses together
 * with its parent (copy on write). The program also compares the free memory
 * before and after.
 */
#include <sys/mman.h>
#include <sys/wait.h>

#include <err.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

#define MAX_THREADS	3
#define PAGES		512
#define PAGE		4096
#define MAX_LOST	1024	/* pages that other processes can use */

static volatile unsigned *mem;
static volatile int arrived, turn, stop;
static int threads = MAX_THREADS;
static unsigned base;		/* the words of this round */

#define WORD(p, t)	mem[(p) * (PAGE / sizeof(unsigned)) + (t)]
#define VALUE(p, t)	(base + (p) * threads + (t))

static long
free_pages(void)
{
	unsigned long pagesize, total, avail, largest, cached;
	FILE *fp;
	int n;

	if ((fp = fopen("/proc/meminfo", "r")) == NULL)
		return -1;
	n = fscanf(fp, "%lu %lu %lu %lu %lu", &pagesize, &total, &avail,
	    &largest, &cached);
	fclose(fp);
	return n == 5 ? (long)(avail + cached) : -1;
}

/* Wait until all threads are here. The threads spin: a thread that gives its CPU
 * away does not look busy to the scheduler, and then all threads can stay on one
 * CPU. Thus the program must not have more threads than there are CPUs: a thread
 * without a CPU makes each wait as long as a time slice.
 */
static void
meet(void)
{
	int now = turn;

	if (__sync_add_and_fetch(&arrived, 1) == threads) {
		arrived = 0;
		__sync_synchronize();
		turn = now + 1;
		return;
	}
	while (turn == now)
		;
}

/* One round of thread T: all threads write to the same page, page after page. */
static void
write_pages(int t)
{
	int p;

	for (p = 0; p < PAGES; p++) {
		meet();
		WORD(p, t) = VALUE(p, t);
	}
	meet();
}

/* The threads live as long as the program: the scheduler needs some time to give
 * each its own CPU.
 */
static void *
writer(void *arg)
{
	for (;;) {
		meet();			/* the main thread has a new round */
		if (stop)
			return NULL;
		write_pages((int)(long)arg);
	}
}

static int
round_of_writes(const char *what)
{
	int p, t, lost = 0;

	base += PAGES * threads;
	meet();
	write_pages(0);
	for (p = 0; p < PAGES; p++)
		for (t = 0; t < threads; t++)
			if (WORD(p, t) != VALUE(p, t))
				lost++;
	if (lost > 0)
		printf("FAIL: %s: %d of %d words are lost\n", what, lost,
		    PAGES * threads);
	return lost > 0;
}

int
main(int argc, char **argv)
{
	int seconds = argc > 1 ? atoi(argv[1]) : 5, failures = 0, status, fd[2];
	int t;
	pthread_t thread[MAX_THREADS];
	long cpus = sysconf(_SC_NPROCESSORS_ONLN);
	time_t end = time(NULL) + seconds;
	long before, after, rounds = 0;
	char c;
	pid_t pid;

	alarm(seconds + 60);
	setvbuf(stdout, NULL, _IONBF, 0);
	if (cpus < 2) {
		printf("1 CPU: there are no page faults at the same time\n");
		return 0;
	}
	if (cpus < threads)
		threads = cpus;
	for (t = 1; t < threads; t++)
		if (pthread_create(&thread[t], NULL, writer, (void *)(long)t))
			errx(1, "pthread_create");
	before = free_pages();
	while (time(NULL) < end && failures == 0) {
		mem = mmap(NULL, PAGES * PAGE, PROT_READ | PROT_WRITE,
		    MAP_ANON | MAP_PRIVATE, -1, 0);
		if (mem == MAP_FAILED)
			err(1, "mmap");
		failures += round_of_writes("new memory");

		/* The child keeps the pages until the threads have written. */
		if (pipe(fd) != 0)
			err(1, "pipe");
		if ((pid = fork()) == -1)
			err(1, "fork");
		if (pid == 0) {
			close(fd[1]);
			(void)read(fd[0], &c, 1);
			_exit(0);
		}
		close(fd[0]);
		failures += round_of_writes("memory of two processes");
		close(fd[1]);
		if (waitpid(pid, &status, 0) != pid || status != 0)
			errx(1, "the child has status 0x%x", status);
		munmap((void *)mem, PAGES * PAGE);
		rounds++;
	}
	stop = 1;
	meet();
	for (t = 1; t < threads; t++)
		pthread_join(thread[t], NULL);
	sleep(1);
	after = free_pages();
	printf("%ld rounds, free pages: %ld before, %ld after\n", rounds,
	    before, after);
	if (before - after > MAX_LOST) {
		printf("FAIL: %ld pages did not come back\n", before - after);
		failures++;
	}
	return failures != 0;
}
