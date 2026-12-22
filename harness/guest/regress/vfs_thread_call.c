/*
 * A thread makes threads while the main thread of the process is in a call of
 * VFS.
 *
 * pm_thread() of VFS copies the process entry of the main thread for the new
 * thread. The copy had the running call of the main thread (fp_func). The next
 * work for the new thread, for example its end, stopped VFS with the panic
 * "worker administration error", and thus the system.
 *
 * The main thread writes and synchronizes a file, thus VFS waits for the file
 * system and handles the messages of PM in this time. A second thread makes
 * threads that end at once, and threads that do a call.
 */
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#define THREADS	2000
#define LIMIT	120		/* seconds */

static volatile int done;
static int failures;

static void *
end_or_call(void *arg)
{

	if (arg != NULL && close(-1) != -1)
		failures++;
	return NULL;
}

static void *
maker(void *arg)
{
	pthread_t t;
	int error, i;

	(void)arg;
	for (i = 0; i < THREADS; i++) {
		error = pthread_create(&t, NULL, end_or_call,
		    i % 2 != 0 ? &done : NULL);
		if (error != 0) {
			printf("FAIL: pthread_create %d gives %d\n", i, error);
			failures++;
			break;
		}
		pthread_join(t, NULL);
	}
	done = 1;
	return NULL;
}

int
main(void)
{
	char name[] = "/usr/tmp/vfs_thread_call.XXXXXX", buf[512] = "";
	pthread_t t;
	long calls = 0;
	int fd;

	alarm(LIMIT);
	if ((fd = mkstemp(name)) == -1) {
		perror("FAIL: mkstemp");
		return 1;
	}
	unlink(name);
	pthread_create(&t, NULL, maker, NULL);
	while (!done) {
		if (pwrite(fd, buf, sizeof(buf), 0) != sizeof(buf) ||
		    fsync(fd) != 0) {
			perror("FAIL: pwrite or fsync");
			failures++;
			break;
		}
		calls++;
	}
	pthread_join(t, NULL);
	printf("%s: %d threads while the main thread did %ld times pwrite and "
	    "fsync\n", failures ? "FAIL" : "ok", THREADS, calls);
	return failures != 0;
}
