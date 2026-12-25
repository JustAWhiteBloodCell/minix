/*
 * thread: threads of a FreeBSD program (docs/freebsd-compat.md, step 1).
 * It checks pthread_create(3) and pthread_join(3) (thr_new, thr_exit),
 * a mutex that 4 threads use at the same time, a condition variable, a
 * rwlock, a semaphore, pthread_cond_timedwait(3) with a time-out, and
 * pthread_kill(3) (thr_kill), the join of many threads that end at
 * once, a barrier (_umtx_op CV_WAIT and CV_BROADCAST), pthread_cancel(3)
 * of a thread in pthread_cond_wait(3) (SIGTHR), pthread_attr_get_np(3)
 * (sysctl kern.sched.cpusetsize), pthread_sigqueue(3) (sigqueue with
 * __SIGQUEUE_TID): the thread gets the value, and objects that two
 * processes share: a process-shared mutex, condition variable and rwlock
 * (UMTX_OP_SHM, and WAITADDR and WAKEADDR of the kernel) and the time from
 * a sem_post(3) of a different process to the end of a sem_wait(3), and
 * that the page of a process-shared object goes away after the end of the
 * process (the pages filled /dev/shm, and pthread_*_init(3) then failed).
 *
 * Root causes that it shows if it fails: the thread calls and _umtx_op of
 * the shim (minix/compat/fbsdshim/sys_thr.c). The join stops if the shim
 * writes the thread ID to child_tid after thr_new: a thread that ended
 * before thr_new returned has written TID_TERMINATED there already.
 *
 * It writes a FAIL: line for each failure and exits with status 1 if a
 * check fails.
 */
#include <dirent.h>
#include <errno.h>
#include <pthread.h>
#include <pthread_np.h>
#include <semaphore.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define NTHREADS	4
#define NLOOPS		20000

static int fail;

#define CHECK(cond, ...) do {						\
	if (!(cond)) {							\
		printf("FAIL: " __VA_ARGS__);				\
		printf("\n");						\
		fail = 1;						\
	}								\
} while (0)

/* With THREAD_VERBOSE in the environment, tell each stage on stderr: it
 * shows where the program stops.
 */
static void
stage(const char *name)
{
	if (getenv("THREAD_VERBOSE") != NULL)
		fprintf(stderr, "stage: %s\n", name);
}

static long counter, rcounter;

/* SIGALRM: the program did not end in time. Tell the counters, which
 * show which lock stopped, and exit.
 */
static void
on_alarm(int sig)
{
	char msg[128];

	(void) sig;
	snprintf(msg, sizeof(msg), "FAIL: time-out: counter %ld rcounter %ld\n",
	    counter, rcounter);
	write(1, msg, strlen(msg));
	_exit(2);
}

static pthread_mutex_t mtx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cond = PTHREAD_COND_INITIALIZER;
static pthread_rwlock_t rw = PTHREAD_RWLOCK_INITIALIZER;
static sem_t sem;
static int ready, go;
static volatile sig_atomic_t usr1;

static void *
adder(void *arg)
{
	int i;

	for (i = 0; i < NLOOPS; i++) {
		pthread_mutex_lock(&mtx);
		counter++;
		pthread_mutex_unlock(&mtx);
		pthread_rwlock_wrlock(&rw);
		rcounter++;
		pthread_rwlock_unlock(&rw);
		if (i % 1000 == 0) {
			pthread_rwlock_rdlock(&rw);
			(void) rcounter;
			pthread_rwlock_unlock(&rw);
		}
	}
	return arg;
}

static void *
waiter(void *arg)
{
	pthread_mutex_lock(&mtx);
	ready++;
	pthread_cond_signal(&cond);
	while (!go)
		pthread_cond_wait(&cond, &mtx);
	pthread_mutex_unlock(&mtx);
	sem_post(&sem);
	return arg;
}

static void *
nothing(void *arg)
{
	return arg;
}

static void
on_usr1(int sig)
{
	(void) sig;
	usr1 = 1;
}

static void *
sleeper(void *arg)
{
	int i;

	for (i = 0; i < 200 && !usr1; i++)
		usleep(10000);
	return (void *) (long) usr1;
}

static pthread_barrier_t barrier;
static int passed[NTHREADS];

static void *
barrier_thread(void *arg)
{
	long i = (long) arg;
	int r;

	r = pthread_barrier_wait(&barrier);
	passed[i] = r == 0 || r == PTHREAD_BARRIER_SERIAL_THREAD;
	return (void *) (long) (r == PTHREAD_BARRIER_SERIAL_THREAD);
}

static void *
cancelled(void *arg)
{
	(void) arg;
	pthread_mutex_lock(&mtx);
	pthread_cleanup_push((void (*)(void *)) pthread_mutex_unlock, &mtx);
	for (;;)
		pthread_cond_wait(&cond, &mtx);
	pthread_cleanup_pop(1);
	return NULL;
}

static void
more(void)
{
	pthread_t t[NTHREADS];
	pthread_attr_t attr;
	void *res;
	long serial = 0;
	int i;

	stage("barrier");
	pthread_barrier_init(&barrier, NULL, NTHREADS);
	for (i = 0; i < NTHREADS; i++)
		pthread_create(&t[i], NULL, barrier_thread, (void *) (long) i);
	for (i = 0; i < NTHREADS; i++) {
		pthread_join(t[i], &res);
		serial += (long) res;
		CHECK(passed[i], "pthread_barrier_wait of thread %d", i);
	}
	CHECK(serial == 1, "%ld threads got PTHREAD_BARRIER_SERIAL_THREAD",
	    serial);

	stage("cancel");
	pthread_create(&t[0], NULL, cancelled, NULL);
	usleep(20000);
	CHECK(pthread_cancel(t[0]) == 0, "pthread_cancel");
	res = NULL;
	CHECK(pthread_join(t[0], &res) == 0 && res == PTHREAD_CANCELED,
	    "pthread_join of a cancelled thread: %p", res);
	CHECK(pthread_mutex_trylock(&mtx) == 0, "the mutex after the cancel");
	pthread_mutex_unlock(&mtx);

	stage("attr_get_np");
	CHECK(pthread_attr_init(&attr) == 0 &&
	    pthread_attr_get_np(pthread_self(), &attr) == 0,
	    "pthread_attr_get_np");
	pthread_attr_destroy(&attr);
}

static volatile sig_atomic_t got_value;
static void *volatile got_thread;

static void
on_queued(int sig, siginfo_t *si, void *ctx)
{
	(void) sig;
	(void) ctx;
	got_value = si->si_value.sival_int;
	got_thread = (void *) pthread_self();
}

static void *
queue_target(void *arg)
{
	sigset_t set;
	int i;

	(void) arg;
	sigemptyset(&set);
	pthread_sigmask(SIG_SETMASK, &set, NULL);
	for (i = 0; i < 2000 && got_value == 0; i++)
		usleep(1000);
	return NULL;
}

/* The main thread blocks the signal: only the target can take it. */
static void
queued(void)
{
	struct sigaction sa;
	union sigval v;
	sigset_t set, old;
	pthread_t t;

	stage("sigqueue");
	memset(&sa, 0, sizeof(sa));
	sa.sa_sigaction = on_queued;
	sa.sa_flags = SA_SIGINFO;
	sigaction(SIGUSR2, &sa, NULL);
	sigemptyset(&set);
	sigaddset(&set, SIGUSR2);
	pthread_sigmask(SIG_BLOCK, &set, &old);
	if (pthread_create(&t, NULL, queue_target, NULL) != 0) {
		CHECK(0, "pthread_create");
		return;
	}
	v.sival_int = 815;
	CHECK(pthread_sigqueue(t, SIGUSR2, v) == 0, "pthread_sigqueue");
	pthread_join(t, NULL);
	CHECK(got_value == 815 && got_thread == (void *) t,
	    "pthread_sigqueue: value %d, thread %s", (int) got_value,
	    got_thread == (void *) t ? "ok" : "wrong");
	pthread_sigmask(SIG_SETMASK, &old, NULL);
}

/* The objects in memory that a child process shares. */
struct shared {
	pthread_mutex_t mtx;
	pthread_cond_t cond;
	pthread_rwlock_t rw;
	sem_t sem, ready;
	volatile int state, reader;
	struct timespec posted;
};

static long
us_between(const struct timespec *a, const struct timespec *b)
{
	return (b->tv_sec - a->tv_sec) * 1000000L +
	    (b->tv_nsec - a->tv_nsec) / 1000;
}

#define PSHARED_ROUNDS		30
#define PSHARED_MEAN_US		3000

/* A wake-up from a different process must come at once. Without a wait in
 * the kernel, a waiter of a different process sees the change only after a
 * time slice (10 ms): the mean time is then approximately 5 ms.
 */
static void
pshared(void)
{
	pthread_mutexattr_t ma;
	pthread_condattr_t ca;
	pthread_rwlockattr_t ra;
	struct shared *sh;
	struct timespec now;
	long total = 0, us;
	pid_t pid;
	int i, status, r;

	stage("pshared");
	sh = mmap(NULL, sizeof(*sh), PROT_READ | PROT_WRITE,
	    MAP_SHARED | MAP_ANON, -1, 0);
	if (sh == MAP_FAILED) {
		CHECK(0, "mmap of shared memory");
		return;
	}
	pthread_mutexattr_init(&ma);
	pthread_mutexattr_setpshared(&ma, PTHREAD_PROCESS_SHARED);
	r = pthread_mutex_init(&sh->mtx, &ma);
	CHECK(r == 0, "pthread_mutex_init of a process-shared mutex: %d", r);
	pthread_condattr_init(&ca);
	pthread_condattr_setpshared(&ca, PTHREAD_PROCESS_SHARED);
	r = pthread_cond_init(&sh->cond, &ca);
	CHECK(r == 0, "pthread_cond_init of a process-shared condition: %d",
	    r);
	pthread_rwlockattr_init(&ra);
	pthread_rwlockattr_setpshared(&ra, PTHREAD_PROCESS_SHARED);
	r = pthread_rwlock_init(&sh->rw, &ra);
	CHECK(r == 0, "pthread_rwlock_init of a process-shared rwlock: %d", r);
	CHECK(sem_init(&sh->sem, 1, 0) == 0 && sem_init(&sh->ready, 1, 0) == 0,
	    "sem_init of process-shared semaphores");
	if (fail)
		return;

	pthread_rwlock_wrlock(&sh->rw);
	if ((pid = fork()) == 0) {
		alarm(30);
		/* The rwlock: the parent has it for writing. */
		pthread_rwlock_rdlock(&sh->rw);
		sh->reader = 1;
		pthread_rwlock_unlock(&sh->rw);
		/* The mutex and the condition variable. */
		pthread_mutex_lock(&sh->mtx);
		sh->state = 1;
		pthread_cond_signal(&sh->cond);
		while (sh->state != 2)
			pthread_cond_wait(&sh->cond, &sh->mtx);
		pthread_mutex_unlock(&sh->mtx);
		/* The semaphore. */
		for (i = 0; i < PSHARED_ROUNDS; i++) {
			sem_post(&sh->ready);
			while (sem_wait(&sh->sem) != 0)
				;
			clock_gettime(CLOCK_MONOTONIC, &now);
			us = us_between(&sh->posted, &now);
			total += us;
		}
		_exit(total / PSHARED_ROUNDS > 255 * 100 ? 255 :
		    (int) (total / PSHARED_ROUNDS / 100));
	}

	usleep(50000);			/* the child waits for the rwlock */
	CHECK(sh->reader == 0, "a reader got a process-shared rwlock that a "
	    "writer has");
	pthread_rwlock_unlock(&sh->rw);

	pthread_mutex_lock(&sh->mtx);
	while (sh->state != 1)
		pthread_cond_wait(&sh->cond, &sh->mtx);
	CHECK(sh->reader == 1, "the reader of a process-shared rwlock");
	sh->state = 2;
	pthread_cond_signal(&sh->cond);
	pthread_mutex_unlock(&sh->mtx);

	for (i = 0; i < PSHARED_ROUNDS; i++) {
		while (sem_wait(&sh->ready) != 0)
			;
		usleep(2000);		/* the child waits in sem_wait */
		clock_gettime(CLOCK_MONOTONIC, &sh->posted);
		sem_post(&sh->sem);
	}
	CHECK(waitpid(pid, &status, 0) == pid && WIFEXITED(status),
	    "the child of the process-shared objects did not end: %#x",
	    status);
	if (WIFEXITED(status))
		CHECK(WEXITSTATUS(status) * 100 < PSHARED_MEAN_US,
		    "a sem_post of a different process wakes sem_wait after "
		    "%d us (mean), not at once", WEXITSTATUS(status) * 100);
	pthread_rwlock_destroy(&sh->rw);
	pthread_cond_destroy(&sh->cond);
	pthread_mutex_destroy(&sh->mtx);
	munmap(sh, sizeof(*sh));
}

/* The number of pages of UMTX_OP_SHM in /dev/shm. */
static int
shm_pages(void)
{
	struct dirent *d;
	DIR *dir;
	int n = 0;

	if ((dir = opendir("/dev/shm")) == NULL)
		return -1;
	while ((d = readdir(dir)) != NULL)
		if (strncmp(d->d_name, ".umtx.", 6) == 0)
			n++;
	closedir(dir);
	return n;
}

#define PSHARED_PROCS	20

/* Processes that make a process-shared mutex in their own memory and exit
 * without pthread_mutex_destroy(3). The next process-shared object removes
 * their pages.
 */
static void
pshared_pages(void)
{
	pthread_mutexattr_t ma;
	pthread_mutex_t m;
	pid_t pid;
	int i, before, after, status;

	stage("pshared pages");
	before = shm_pages();
	for (i = 0; i < PSHARED_PROCS; i++) {
		if ((pid = fork()) == 0) {
			pthread_mutexattr_init(&ma);
			pthread_mutexattr_setpshared(&ma,
			    PTHREAD_PROCESS_SHARED);
			_exit(pthread_mutex_init(&m, &ma) == 0 ? 0 : 1);
		}
		CHECK(pid > 0 && waitpid(pid, &status, 0) == pid &&
		    WIFEXITED(status) && WEXITSTATUS(status) == 0,
		    "a process-shared mutex in child %d", i);
	}
	pthread_mutexattr_init(&ma);
	pthread_mutexattr_setpshared(&ma, PTHREAD_PROCESS_SHARED);
	CHECK(pthread_mutex_init(&m, &ma) == 0, "a process-shared mutex");
	after = shm_pages();
	CHECK(before >= 0 && after <= before + 1,
	    "%d pages of process-shared objects stay after the end of %d "
	    "processes (%d before)", after, PSHARED_PROCS, before);
	pthread_mutex_destroy(&m);
}

int
main(int argc, char **argv)
{
	pthread_t t[NTHREADS];
	struct timespec ts, a, b;
	void *res;
	long ms;
	int i, r;

	(void) argc;
	signal(SIGALRM, on_alarm);
	alarm(60);
	stage("mutex");
	for (i = 0; i < NTHREADS; i++)
		CHECK(pthread_create(&t[i], NULL, adder, (void *) (long) i) == 0,
		    "pthread_create %d", i);
	stage("join");
	for (i = 0; i < NTHREADS; i++) {
		res = NULL;
		CHECK(pthread_join(t[i], &res) == 0 && res == (void *) (long) i,
		    "pthread_join %d: %p", i, res);
	}
	CHECK(counter == NTHREADS * NLOOPS, "mutex counter %ld", counter);
	CHECK(rcounter == NTHREADS * NLOOPS, "rwlock counter %ld", rcounter);

	stage("short threads");
	for (i = 0; i < 300; i++) {
		CHECK(pthread_create(&t[0], NULL, nothing, NULL) == 0,
		    "pthread_create of short thread %d", i);
		pthread_join(t[0], NULL);
	}

	stage("cond");
	sem_init(&sem, 0, 0);
	for (i = 0; i < NTHREADS; i++)
		pthread_create(&t[i], NULL, waiter, NULL);
	pthread_mutex_lock(&mtx);
	while (ready < NTHREADS)
		pthread_cond_wait(&cond, &mtx);
	go = 1;
	pthread_cond_broadcast(&cond);
	pthread_mutex_unlock(&mtx);
	for (i = 0; i < NTHREADS; i++) {
		clock_gettime(CLOCK_REALTIME, &ts);
		ts.tv_sec += 5;
		CHECK(sem_timedwait(&sem, &ts) == 0, "sem_timedwait %d: errno %d",
		    i, errno);
	}
	for (i = 0; i < NTHREADS; i++)
		pthread_join(t[i], NULL);

	stage("timedwait");
	pthread_mutex_lock(&mtx);
	clock_gettime(CLOCK_MONOTONIC, &a);
	clock_gettime(CLOCK_REALTIME, &ts);
	ts.tv_nsec += 100000000;
	if (ts.tv_nsec >= 1000000000) {
		ts.tv_sec++;
		ts.tv_nsec -= 1000000000;
	}
	do
		r = pthread_cond_timedwait(&cond, &mtx, &ts);
	while (r == 0);
	clock_gettime(CLOCK_MONOTONIC, &b);
	pthread_mutex_unlock(&mtx);
	ms = (b.tv_sec - a.tv_sec) * 1000 + (b.tv_nsec - a.tv_nsec) / 1000000;
	CHECK(r == ETIMEDOUT && ms >= 80 && ms < 2000,
	    "pthread_cond_timedwait: %d after %ld ms", r, ms);

	stage("kill");
	signal(SIGUSR1, on_usr1);
	pthread_create(&t[0], NULL, sleeper, NULL);
	usleep(20000);
	CHECK(pthread_kill(t[0], SIGUSR1) == 0, "pthread_kill");
	res = NULL;
	pthread_join(t[0], &res);
	CHECK(res == (void *) 1L, "SIGUSR1 to a thread");

	more();
	queued();
	pshared();
	pshared_pages();

	printf("%s: %s\n", argv[0], fail ? "FAIL" : "PASS");
	return fail;
}
