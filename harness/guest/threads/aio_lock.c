/*
 * The worker threads of asynchronous I/O can wait for the lock of the aio
 * code in a program that uses libpthread.
 *
 * Root cause: a thread that finds the lock taken gives up the CPU and tries
 * again. <sched.h> gives sched_yield(3) the name __libc_thr_yield, which is
 * a function of libpthread in a program that uses libpthread. That function
 * writes to the pthread structure of the thread (pt_blocking). A worker is a
 * thread of libc and has no pthread structure, thus it wrote to address
 * 0x210 and the program got SIGSEGV.
 *
 * Several threads submit short jobs and wait for them. The threads and the
 * workers all use the lock, so workers often find it taken.
 */
#include <aio.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define THREADS		4
#define JOBS		4000	/* jobs of each thread */
#define TIME_LIMIT	120	/* seconds */

static int fd;

static void *
submitter(void *arg)
{
	const struct aiocb *list[1];
	struct aiocb cb;
	char buf[1];
	int i;

	(void)arg;
	list[0] = &cb;
	for (i = 0; i < JOBS; i++) {
		memset(&cb, 0, sizeof(cb));
		cb.aio_fildes = fd;
		cb.aio_buf = buf;
		cb.aio_nbytes = sizeof(buf);
		if (aio_read(&cb) != 0)
			return "aio_read";
		while (aio_error(&cb) == EINPROGRESS)
			(void)aio_suspend(list, 1, NULL);
		if (aio_return(&cb) != 1)
			return "aio_return";
	}
	return NULL;
}

int
main(void)
{
	pthread_t threads[THREADS];
	void *error;
	int i, failed;

	alarm(TIME_LIMIT);
	if ((fd = open("/dev/zero", O_RDONLY)) < 0) {
		printf("FAIL: open /dev/zero: %s\n", strerror(errno));
		return 1;
	}
	for (i = 0; i < THREADS; i++) {
		if (pthread_create(&threads[i], NULL, submitter, NULL) != 0) {
			printf("FAIL: pthread_create\n");
			return 1;
		}
	}
	failed = 0;
	for (i = 0; i < THREADS; i++) {
		pthread_join(threads[i], &error);
		if (error != NULL) {
			printf("FAIL: %s in thread %d\n", (char *)error, i);
			failed = 1;
		}
	}
	if (!failed)
		printf("PASS: %d jobs of %d threads\n", THREADS * JOBS,
		    THREADS);
	return failed;
}
