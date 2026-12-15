/*
 * Check that kevent(2) is a cancellation point: pthread_cancel(3) ends a
 * thread that waits in it.
 */
#include <sys/event.h>

#include <pthread.h>
#include <stdio.h>
#include <unistd.h>

static int kq;
static volatile int cleanup_ran;

static void cleanup(void *arg)
{
	(void)arg;
	cleanup_ran++;
}

static void *waiter(void *arg)
{
	struct kevent ev;

	(void)arg;
	pthread_cleanup_push(cleanup, NULL);
	kevent(kq, NULL, 0, &ev, 1, NULL);
	pthread_cleanup_pop(0);
	return NULL;
}

int main(void)
{
	pthread_t t;
	void *ret;
	int ok;

	if ((kq = kqueue()) < 0) {
		printf("FAIL  kqueue\n");
		return 1;
	}
	pthread_create(&t, NULL, waiter, NULL);
	usleep(200000);
	pthread_cancel(t);
	pthread_join(t, &ret);
	ok = ret == PTHREAD_CANCELED && cleanup_ran == 1;
	printf("%s  pthread_cancel ends a wait in kevent\n",
	    ok ? "PASS" : "FAIL");
	return !ok;
}
