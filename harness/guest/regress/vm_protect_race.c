/*
 * mprotect(2), munmap(2) and page faults of the threads of one process at the
 * same time: 'vm_protect_race SECONDS'.
 *
 * Each of 3 threads uses its own pages of one mapping. For each page, it writes
 * a word, makes the page read-only, reads the word, and makes the page writable
 * again. It removes each fourth page. mprotect(2) of one page splits the region
 * that has the page, thus the threads change the same region and the same list
 * of regions all the time. If two threads of VM do this at the same time,
 * without the lock of the space, the list is damaged: a page is lost, a call
 * fails, or VM stops.
 *
 * After each round, a page must have the protection of the last call: a child
 * reads and writes each page, and gets a signal only for the read-only pages.
 */
#include <sys/mman.h>
#include <sys/wait.h>

#include <err.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define THREADS		3
#define PAGES		192	/* a multiple of THREADS */
#define PAGE		4096

static char *mem;
static volatile int arrived, turn, stop, failures;

#define ADDR(p)		(mem + (p) * PAGE)
#define WORD(p)		(*(volatile unsigned *)ADDR(p))
#define VALUE(p)	(0x5a000000U + (p))
#define REMOVED(p)	((p) / THREADS % 4 == 3)
#define READ_ONLY(p)	((p) / THREADS % 4 == 1)

static void
fail(const char *what, int p)
{
	printf("FAIL: %s, page %d\n", what, p);
	(void)__sync_fetch_and_add(&failures, 1);
}

/* Wait until all threads are here. The threads spin, so that the scheduler gives
 * each its own CPU.
 */
static void
meet(void)
{
	int now = turn;

	if (__sync_add_and_fetch(&arrived, 1) == THREADS) {
		arrived = 0;
		__sync_synchronize();
		turn = now + 1;
		return;
	}
	while (turn == now)
		;
}

/* The pages of the threads alternate: neighbours are in the same region. */
static void
change_pages(int t)
{
	int p;

	for (p = t; p < PAGES; p += THREADS) {
		WORD(p) = VALUE(p);
		if (mprotect(ADDR(p), PAGE, PROT_READ) != 0)
			fail("mprotect to read-only", p);
		if (WORD(p) != VALUE(p))
			fail("the word is lost after mprotect", p);
		if (REMOVED(p)) {
			if (munmap(ADDR(p), PAGE) != 0)
				fail("munmap", p);
		} else if (!READ_ONLY(p)) {
			if (mprotect(ADDR(p), PAGE, PROT_READ | PROT_WRITE)
			    != 0)
				fail("mprotect to writable", p);
			else
				WORD(p) = VALUE(p);
		}
	}
	meet();
}

static void *
changer(void *arg)
{
	for (;;) {
		meet();			/* the main thread has a new round */
		if (stop)
			return NULL;
		change_pages((int)(long)arg);
	}
}

/* Write to page P in a child. Return the signal that ends the child, or 0. */
static int
write_signal(int p)
{
	int status;
	pid_t pid;

	if ((pid = fork()) == -1)
		err(1, "fork");
	if (pid == 0) {
		WORD(p) = 1;
		_exit(0);
	}
	if (waitpid(pid, &status, 0) != pid)
		err(1, "waitpid");
	return WIFSIGNALED(status) ? WTERMSIG(status) : 0;
}

int
main(int argc, char **argv)
{
	int seconds = argc > 1 ? atoi(argv[1]) : 5, p, t;
	time_t end = time(NULL) + seconds;
	pthread_t thread[THREADS];
	long rounds = 0;

	alarm(seconds + 60);
	setvbuf(stdout, NULL, _IONBF, 0);
	for (t = 1; t < THREADS; t++)
		if (pthread_create(&thread[t], NULL, changer, (void *)(long)t))
			errx(1, "pthread_create");
	while (time(NULL) < end && failures == 0) {
		mem = mmap(NULL, PAGES * PAGE, PROT_READ | PROT_WRITE,
		    MAP_ANON | MAP_PRIVATE, -1, 0);
		if (mem == MAP_FAILED)
			err(1, "mmap");
		meet();
		change_pages(0);
		for (p = 0; p < PAGES; p++)
			if (!REMOVED(p) && WORD(p) != VALUE(p))
				fail("the word is lost after the round", p);
		munmap(mem, PAGES * PAGE);
		rounds++;
	}

	/* The last state of the pages, in one more round. */
	mem = mmap(NULL, PAGES * PAGE, PROT_READ | PROT_WRITE,
	    MAP_ANON | MAP_PRIVATE, -1, 0);
	if (mem == MAP_FAILED)
		err(1, "mmap");
	meet();
	change_pages(0);
	for (p = 0; p < 8 * THREADS; p++) {
		t = write_signal(p);
		if ((REMOVED(p) || READ_ONLY(p)) != (t == SIGSEGV))
			fail("the page has the wrong protection", p);
	}

	stop = 1;
	meet();
	for (t = 1; t < THREADS; t++)
		pthread_join(thread[t], NULL);
	printf("%ld rounds, %d failures\n", rounds, failures);
	return failures != 0;
}
