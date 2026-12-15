/*
 * Check that mq_receive(3) and mq_timedsend(3) are cancellation points:
 * pthread_cancel(3) ends a thread that waits in them.
 */
#include <errno.h>
#include <fcntl.h>
#include <mqueue.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define QNAME	"/threads_mq_cancel"

static mqd_t q;
static volatile int cleanup_ran;

static void cleanup(void *arg)
{
	(void)arg;
	cleanup_ran++;
}

static void *receiver(void *arg)
{
	char buf[64];

	(void)arg;
	pthread_cleanup_push(cleanup, NULL);
	mq_receive(q, buf, sizeof(buf), NULL);
	pthread_cleanup_pop(0);
	return NULL;
}

static void *sender(void *arg)
{
	struct timespec ts;

	(void)arg;
	clock_gettime(CLOCK_REALTIME, &ts);
	ts.tv_sec += 30;
	pthread_cleanup_push(cleanup, NULL);
	mq_timedsend(q, "x", 1, 0, &ts);
	pthread_cleanup_pop(0);
	return NULL;
}

static int run(const char *title, void *(*fn)(void *))
{
	pthread_t t;
	void *ret;
	int ok;

	cleanup_ran = 0;
	pthread_create(&t, NULL, fn, NULL);
	usleep(200000);
	pthread_cancel(t);
	pthread_join(t, &ret);
	ok = ret == PTHREAD_CANCELED && cleanup_ran == 1;
	printf("%s  %s\n", ok ? "PASS" : "FAIL", title);
	return ok;
}

int main(void)
{
	struct mq_attr attr;
	int ok;

	mq_unlink(QNAME);
	memset(&attr, 0, sizeof(attr));
	attr.mq_maxmsg = 1;
	attr.mq_msgsize = 64;
	q = mq_open(QNAME, O_RDWR | O_CREAT, 0600, &attr);
	if (q == (mqd_t)-1) {
		printf("FAIL  mq_open: %s\n", strerror(errno));
		return 1;
	}
	ok = run("pthread_cancel ends a wait in mq_receive", receiver);
	mq_send(q, "full", 5, 0);
	ok &= run("pthread_cancel ends a wait in mq_timedsend", sender);
	mq_close(q);
	mq_unlink(QNAME);
	return !ok;
}
