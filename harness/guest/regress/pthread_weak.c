/*
 * A library that starts threads can be linked into a program without
 * libpthread. OpenSSL 3 (libcrypto) calls pthread_create for its thread
 * pool, and most programs that use libcrypto do not use threads.
 *
 * Root cause of the check: libc did not have the weak entry points
 * __libc_thr_create and __libc_thr_attr_*, thus the static link of such a
 * program failed. With _NETBSD_PTHREAD_CREATE_WEAK, <pthread.h> maps
 * pthread_create and pthread_attr_* to these names. Without libpthread,
 * __libc_thr_create returns EOPNOTSUPP. With libpthread, it starts the
 * thread. The check is compiled twice: without libpthread, and with
 * -DTHREADED and libpthread.
 */
#define _NETBSD_PTHREAD_CREATE_WEAK
#include <pthread.h>

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static void *
worker(void *arg)
{
	*(int *)arg = 42;
	return NULL;
}

int
main(void)
{
	pthread_attr_t attr;
	pthread_t t;
	int value = 0, r;

	alarm(30);
	if ((r = pthread_attr_init(&attr)) != 0) {
		printf("FAIL: pthread_attr_init: %s\n", strerror(r));
		return 1;
	}
	if ((r = pthread_attr_setdetachstate(&attr,
	    PTHREAD_CREATE_JOINABLE)) != 0) {
		printf("FAIL: pthread_attr_setdetachstate: %s\n", strerror(r));
		return 1;
	}
	r = pthread_create(&t, &attr, worker, &value);
	pthread_attr_destroy(&attr);
#ifndef THREADED
	if (r != EOPNOTSUPP) {
		printf("FAIL: pthread_create without libpthread gives %d, "
		    "not EOPNOTSUPP\n", r);
		return 1;
	}
#else
	if (r != 0) {
		printf("FAIL: pthread_create: %s\n", strerror(r));
		return 1;
	}
	if ((r = pthread_join(t, NULL)) != 0 || value != 42) {
		printf("FAIL: the thread did not run (%d, %d)\n", r, value);
		return 1;
	}
#endif
	return 0;
}
