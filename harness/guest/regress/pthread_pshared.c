/*
 * pthread_pshared: process-shared mutexes and condition variables.
 *
 * Root cause: libpthread did not have pthread_mutexattr_setpshared(),
 * pthread_condattr_setpshared() and their get functions (POSIX), thus
 * libxshmfence (the fences of DRI3, needed by Mesa) did not compile. The
 * waiters of the mutexes and condition variables of libpthread park with
 * the LWP numbers of the process, thus they do not work between
 * processes. A process-shared object waits with the WAITADDR call of the
 * kernel on its 32-bit word in shared memory.
 *
 * The checks: the attributes; two processes that add to a counter in
 * shared memory under one shared mutex lose no addition; a process waits
 * on a shared condition variable for a change of the other process; a
 * timed wait on the condition variable and a timed lock of a held mutex
 * give ETIMEDOUT; trylock of a held mutex gives EBUSY.
 */
#include <sys/mman.h>
#include <sys/wait.h>

#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <time.h>
#include <unistd.h>

#define ADDS	50000

struct shared {
	pthread_mutex_t	m;
	pthread_cond_t	c;
	int		counter;
	volatile int	state;
};

static int failures;

static void
check(int ok, const char *what)
{
	if (!ok) {
		printf("FAIL: %s\n", what);
		failures++;
	}
}

static void
deadline(struct timespec *ts, long ms)
{
	clock_gettime(CLOCK_REALTIME, ts);
	ts->tv_sec += ms / 1000;
	ts->tv_nsec += (ms % 1000) * 1000000L;
	if (ts->tv_nsec >= 1000000000L) {
		ts->tv_sec++;
		ts->tv_nsec -= 1000000000L;
	}
}

static void
add(struct shared *sh)
{
	int i;

	for (i = 0; i < ADDS; i++) {
		pthread_mutex_lock(&sh->m);
		sh->counter++;
		pthread_mutex_unlock(&sh->m);
	}
}

int
main(void)
{
	pthread_mutexattr_t ma;
	pthread_condattr_t ca;
	struct shared *sh;
	struct timespec ts;
	pid_t child;
	int v, status;

	setvbuf(stdout, NULL, _IONBF, 0);
	alarm(60);
	pthread_mutexattr_init(&ma);
	v = -1;
	check(pthread_mutexattr_getpshared(&ma, &v) == 0 &&
	    v == PTHREAD_PROCESS_PRIVATE, "a new mutex attribute is private");
	check(pthread_mutexattr_setpshared(&ma, 7) == EINVAL,
	    "mutex: a bad value gives EINVAL");
	check(pthread_mutexattr_setpshared(&ma, PTHREAD_PROCESS_SHARED) == 0,
	    "mutex: PTHREAD_PROCESS_SHARED is accepted");
	check(pthread_mutexattr_getpshared(&ma, &v) == 0 &&
	    v == PTHREAD_PROCESS_SHARED &&
	    pthread_mutexattr_gettype(&ma, &v) == 0 &&
	    v == PTHREAD_MUTEX_DEFAULT,
	    "mutex: the attribute is shared, and the type does not change");

	pthread_condattr_init(&ca);
	check(pthread_condattr_getpshared(&ca, &v) == 0 &&
	    v == PTHREAD_PROCESS_PRIVATE, "a new condition attribute is private");
	check(pthread_condattr_setpshared(&ca, 7) == EINVAL,
	    "condition: a bad value gives EINVAL");
	check(pthread_condattr_setpshared(&ca, PTHREAD_PROCESS_SHARED) == 0 &&
	    pthread_condattr_getpshared(&ca, &v) == 0 &&
	    v == PTHREAD_PROCESS_SHARED,
	    "condition: PTHREAD_PROCESS_SHARED is accepted");

	sh = mmap(NULL, sizeof(*sh), PROT_READ | PROT_WRITE,
	    MAP_SHARED | MAP_ANON, -1, 0);
	if (sh == MAP_FAILED) {
		perror("FAIL: mmap");
		return 1;
	}
	check(pthread_mutex_init(&sh->m, &ma) == 0, "pthread_mutex_init, shared");
	check(pthread_cond_init(&sh->c, &ca) == 0, "pthread_cond_init, shared");

	child = fork();
	if (child == 0) {
		add(sh);
		/* Wait until the parent sets state 1, then answer with 2. */
		pthread_mutex_lock(&sh->m);
		while (sh->state != 1)
			pthread_cond_wait(&sh->c, &sh->m);
		sh->state = 2;
		pthread_cond_broadcast(&sh->c);
		pthread_mutex_unlock(&sh->m);
		/* After the timed wait of the parent (state 4), hold the mutex
		 * for the trylock and the timed lock of the parent.
		 */
		pthread_mutex_lock(&sh->m);
		sh->state = 3;
		pthread_cond_broadcast(&sh->c);
		while (sh->state != 4)
			pthread_cond_wait(&sh->c, &sh->m);
		sh->state = 5;
		sleep(2);
		pthread_mutex_unlock(&sh->m);
		_exit(0);
	}
	add(sh);
	pthread_mutex_lock(&sh->m);
	sh->state = 1;
	pthread_cond_signal(&sh->c);
	while (sh->state < 2)
		pthread_cond_wait(&sh->c, &sh->m);
	check(sh->state >= 2, "a shared condition variable wakes the other "
	    "process");
	while (sh->state < 3)
		pthread_cond_wait(&sh->c, &sh->m);
	deadline(&ts, 200);
	check(pthread_cond_timedwait(&sh->c, &sh->m, &ts) == ETIMEDOUT,
	    "a timed wait on a shared condition variable gives ETIMEDOUT");
	sh->state = 4;
	pthread_cond_broadcast(&sh->c);
	pthread_mutex_unlock(&sh->m);
	while (sh->state != 5)
		usleep(10000);
	check(pthread_mutex_trylock(&sh->m) == EBUSY,
	    "trylock of a shared mutex that the other process holds: EBUSY");
	deadline(&ts, 300);
	check(pthread_mutex_timedlock(&sh->m, &ts) == ETIMEDOUT,
	    "timed lock of a shared mutex that the other process holds: "
	    "ETIMEDOUT");
	check(pthread_mutex_lock(&sh->m) == 0,
	    "the lock of the shared mutex after the other process unlocks it");
	pthread_mutex_unlock(&sh->m);
	waitpid(child, &status, 0);
	check(sh->counter == 2 * ADDS,
	    "two processes add to a counter under a shared mutex");
	if (sh->counter != 2 * ADDS)
		printf("counter %d, expected %d\n", sh->counter, 2 * ADDS);

	if (failures == 0)
		printf("pthread_pshared: all checks pass\n");
	return failures != 0;
}
