/*
 * Check that the dynamic linker locks its state. dl_iterate_phdr(3) holds
 * the shared rtld lock while its callback runs. dlopen(3) needs the
 * exclusive lock, so a dlopen in another thread must wait until the
 * callback returns. If the lock does nothing, threads can change the state
 * of rtld at the same time: for example, two threads that allocate TLS
 * blocks can get the same memory.
 */
#include <dlfcn.h>
#include <link.h>
#include <pthread.h>
#include <stdio.h>
#include <time.h>
#include <unistd.h>

static volatile int in_callback;
static double callback_end, dlopen_end;

static double now(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec + ts.tv_nsec / 1e9;
}

static int callback(struct dl_phdr_info *info, size_t size, void *arg)
{
	in_callback = 1;
	usleep(500000);
	callback_end = now();
	return 1;	/* stop after the first object */
}

static void *iterate_thread(void *arg)
{
	dl_iterate_phdr(callback, NULL);
	return NULL;
}

int
main(void)
{
	pthread_t t;
	void *handle;
	int ok;

	pthread_create(&t, NULL, iterate_thread, NULL);
	while (!in_callback)
		usleep(1000);
	handle = dlopen("./tlsmod.so", RTLD_NOW);
	dlopen_end = now();
	pthread_join(t, NULL);
	ok = handle != NULL && dlopen_end >= callback_end;
	printf("%s  dlopen waits for a dl_iterate_phdr callback in another "
	    "thread\n", ok ? "PASS" : "FAIL");
	return !ok;
}
