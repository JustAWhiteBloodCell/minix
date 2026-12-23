/*
 * VM stops many processes at the same time: 'vm_stop_race SECONDS'.
 *
 * Each of 4 processes has two threads that only run, and a main thread that
 * maps a page, writes to it and removes it, again and again. For each removal,
 * the kernel stops all threads of the process. For a thread that runs on
 * another CPU, it asks that CPU to do this, and waits. Each CPU has a place for
 * one such request.
 *
 * With threads in VM (vm_threads=N), several CPUs ask the same CPU at the same
 * time. If a CPU does not look at the place again after it waited for it, it
 * replaces the request of another CPU. That process then does not stop, and the
 * kernel panics: assert "RTS_ISSET(p, RTS_VMINHIBIT)". The panic can stay
 * without a message: then the node only stops.
 */
#include <sys/mman.h>
#include <sys/wait.h>

#include <err.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

#define PROCESSES	4
#define SPINNERS	2
#define PAGE		4096

static volatile int stop;

static void *
spin(void *arg)
{
	volatile unsigned long *count = arg;

	while (!stop)
		(*count)++;
	return NULL;
}

static int
change_memory(int n, time_t end)
{
	unsigned long count[SPINNERS] = { 0 };
	pthread_t thread[SPINNERS];
	volatile char *page;
	long changes = 0;
	int i;

	for (i = 0; i < SPINNERS; i++)
		if (pthread_create(&thread[i], NULL, spin, &count[i]))
			errx(1, "pthread_create");
	while (time(NULL) < end) {
		page = mmap(NULL, PAGE, PROT_READ | PROT_WRITE,
		    MAP_ANON | MAP_PRIVATE, -1, 0);
		if (page == MAP_FAILED)
			err(1, "mmap");
		*page = 1;
		if (munmap((void *)page, PAGE) != 0)
			err(1, "munmap");
		changes++;
	}
	stop = 1;
	for (i = 0; i < SPINNERS; i++)
		pthread_join(thread[i], NULL);
	printf("process %d: %ld changes\n", n, changes);
	return 0;
}

int
main(int argc, char **argv)
{
	int seconds = argc > 1 ? atoi(argv[1]) : 5, n, status, failures = 0;
	time_t end = time(NULL) + seconds;

	setvbuf(stdout, NULL, _IONBF, 0);
	for (n = 0; n < PROCESSES; n++)
		switch (fork()) {
		case -1:
			err(1, "fork");
		case 0:
			alarm(seconds + 30);
			_exit(change_memory(n, end));
		}
	while (wait(&status) != -1)
		if (status != 0) {
			printf("FAIL: a process has status 0x%x\n", status);
			failures++;
		}
	return failures != 0;
}
