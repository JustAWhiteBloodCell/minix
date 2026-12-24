/*
 * pthread_pshared: the attributes of process-shared mutexes and condition
 * variables.
 *
 * Root cause: libpthread did not have pthread_mutexattr_setpshared(),
 * pthread_condattr_setpshared() and their get functions (POSIX), thus
 * libxshmfence (the fences of DRI3, needed by Mesa) did not compile.
 * The mutexes and condition variables are private to a process: the
 * waiters park with the LWP numbers of the process. A shared object needs
 * a wait of the kernel on an address of shared memory, thus
 * PTHREAD_PROCESS_SHARED gives ENOSYS, as in NetBSD.
 */
#include <errno.h>
#include <pthread.h>
#include <stdio.h>

static int failures;

static void
check(int ok, const char *what)
{
	if (!ok) {
		printf("FAIL: %s\n", what);
		failures++;
	}
}

int
main(void)
{
	pthread_mutexattr_t ma;
	pthread_condattr_t ca;
	pthread_mutex_t m;
	pthread_cond_t c;
	int v;

	pthread_mutexattr_init(&ma);
	v = -1;
	check(pthread_mutexattr_getpshared(&ma, &v) == 0 &&
	    v == PTHREAD_PROCESS_PRIVATE, "a new mutex attribute is private");
	check(pthread_mutexattr_setpshared(&ma, PTHREAD_PROCESS_PRIVATE) == 0,
	    "mutex: PTHREAD_PROCESS_PRIVATE is accepted");
	check(pthread_mutexattr_setpshared(&ma, PTHREAD_PROCESS_SHARED) == ENOSYS,
	    "mutex: PTHREAD_PROCESS_SHARED gives ENOSYS");
	check(pthread_mutexattr_setpshared(&ma, 7) == EINVAL,
	    "mutex: a bad value gives EINVAL");
	check(pthread_mutex_init(&m, &ma) == 0 && pthread_mutex_lock(&m) == 0 &&
	    pthread_mutex_unlock(&m) == 0,
	    "a mutex with the private attribute works");

	pthread_condattr_init(&ca);
	v = -1;
	check(pthread_condattr_getpshared(&ca, &v) == 0 &&
	    v == PTHREAD_PROCESS_PRIVATE, "a new condition attribute is private");
	check(pthread_condattr_setpshared(&ca, PTHREAD_PROCESS_PRIVATE) == 0,
	    "condition: PTHREAD_PROCESS_PRIVATE is accepted");
	check(pthread_condattr_setpshared(&ca, PTHREAD_PROCESS_SHARED) == ENOSYS,
	    "condition: PTHREAD_PROCESS_SHARED gives ENOSYS");
	check(pthread_condattr_setpshared(&ca, 7) == EINVAL,
	    "condition: a bad value gives EINVAL");
	check(pthread_cond_init(&c, &ca) == 0 && pthread_cond_signal(&c) == 0,
	    "a condition variable with the private attribute works");

	if (failures == 0)
		printf("pthread_pshared: all checks pass\n");
	return failures != 0;
}
