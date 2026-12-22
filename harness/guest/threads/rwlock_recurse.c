/*
 * A thread that has a read lock can take the same lock for reading again,
 * also when a writer waits (POSIX: "a thread may hold multiple concurrent read
 * locks"). libpthread put the second lock behind the writer. The writer
 * waited for the first lock: a deadlock. ztest of ZFS did this.
 *
 * The program also checks that a thread without a read lock waits for the
 * writer: a stream of readers must not stop a writer.
 */
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define LIMIT	20		/* seconds */

static pthread_rwlock_t rw = PTHREAD_RWLOCK_INITIALIZER;
static volatile int written;
static int failures;

static void
check(int ok, const char *what)
{

	printf("%s: %s\n", ok ? "ok" : "FAIL", what);
	failures += !ok;
}

static void
on_alarm(int sig)
{
	static const char msg[] = "FAIL: the second read lock waits for the "
	    "writer (deadlock)\n";

	(void)sig;
	(void)write(STDOUT_FILENO, msg, sizeof(msg) - 1);
	_exit(1);
}

static void *
writer(void *arg)
{

	(void)arg;
	pthread_rwlock_wrlock(&rw);
	written = 1;
	pthread_rwlock_unlock(&rw);
	return NULL;
}

/* A thread that has no read lock. Return the result of its try. */
static void *
reader(void *arg)
{

	*(int *)arg = pthread_rwlock_tryrdlock(&rw);
	if (*(int *)arg == 0)
		pthread_rwlock_unlock(&rw);
	return NULL;
}

static int
try_from_thread(void)
{
	pthread_t t;
	int error = -1;

	pthread_create(&t, NULL, reader, &error);
	pthread_join(t, NULL);
	return error;
}

int
main(void)
{
	pthread_t t;

	setvbuf(stdout, NULL, _IONBF, 0);
	signal(SIGALRM, on_alarm);
	alarm(LIMIT);

	check(pthread_rwlock_rdlock(&rw) == 0, "the first read lock");
	pthread_create(&t, NULL, writer, NULL);

	/* The lock refuses new readers from the time that the writer waits. */
	while (try_from_thread() == 0)
		usleep(1000);
	check(try_from_thread() == EBUSY,
	    "a thread without a read lock waits for the writer");

	check(pthread_rwlock_tryrdlock(&rw) == 0,
	    "pthread_rwlock_tryrdlock while a writer waits");
	check(pthread_rwlock_rdlock(&rw) == 0,
	    "pthread_rwlock_rdlock while a writer waits");
	check(!written, "the writer waits for all read locks");

	pthread_rwlock_unlock(&rw);
	pthread_rwlock_unlock(&rw);
	usleep(10000);
	check(!written, "the writer waits for the last read lock");
	pthread_rwlock_unlock(&rw);
	pthread_join(t, NULL);
	check(written, "the writer gets the lock");
	check(try_from_thread() == 0, "the lock is free at the end");
	return failures != 0;
}
