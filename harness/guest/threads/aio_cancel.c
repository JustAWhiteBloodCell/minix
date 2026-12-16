/*
 * Check that aio_suspend(2) is a cancellation point: pthread_cancel(3) ends
 * a thread that waits in it.
 */
#include <aio.h>
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

/* The read can complete after main() returns, so its buffer is static. */
static struct aiocb cb;
static char buf[16];
static volatile int cleanup_ran;

static void cleanup(void *arg)
{
	(void)arg;
	cleanup_ran++;
}

static void *waiter(void *arg)
{
	const struct aiocb *list[1] = { &cb };

	(void)arg;
	pthread_cleanup_push(cleanup, NULL);
	aio_suspend(list, 1, NULL);
	pthread_cleanup_pop(0);
	return NULL;
}

int main(void)
{
	const struct aiocb *list[1] = { &cb };
	pthread_t t;
	void *ret;
	int fds[2], ok;

	pipe(fds);
	memset(&cb, 0, sizeof(cb));
	cb.aio_fildes = fds[0];
	cb.aio_buf = buf;
	cb.aio_nbytes = sizeof(buf);
	if (aio_read(&cb) != 0) {
		printf("FAIL  aio_read\n");
		return 1;
	}
	pthread_create(&t, NULL, waiter, NULL);
	usleep(200000);
	pthread_cancel(t);
	pthread_join(t, &ret);
	ok = ret == PTHREAD_CANCELED && cleanup_ran == 1;
	printf("%s  pthread_cancel ends a wait in aio_suspend\n",
	    ok ? "PASS" : "FAIL");
	/* Complete the read before the exit. */
	write(fds[1], "x", 1);
	while (aio_error(&cb) == EINPROGRESS)
		aio_suspend(list, 1, NULL);
	if (aio_return(&cb) != 1) {
		printf("FAIL  aio_return after the write\n");
		return 1;
	}
	return !ok;
}
