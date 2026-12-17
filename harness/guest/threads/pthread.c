/*
 * Check libpthread, and the parts of libc that threads use: errno, malloc
 * and stdio.
 *
 * The program prints one line for each check and exits with status 0 only
 * if all checks pass. Each check runs in a child process, so that a check
 * that hangs or crashes cannot stop the others.
 */
#include <sys/wait.h>
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <semaphore.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define CHILD_SECONDS	20
#define NTHREADS	4

static int failures;

static void check(const char *title, int ok)
{
	printf("%s  %s\n", ok ? "PASS" : "FAIL", title);
	fflush(stdout);
	failures += !ok;
}

static double now(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return ts.tv_sec + ts.tv_nsec / 1e9;
}

/* Run 'func' in a child process. Return its exit status, or -1. */
static int in_child(int (*func)(void))
{
	pid_t pid;
	int status, i;

	fflush(stdout);
	if ((pid = fork()) == 0) {
		alarm(CHILD_SECONDS);
		_exit(func());
	}
	if (pid < 0)
		return -1;
	for (i = 0; i < (CHILD_SECONDS + 2) * 100; i++) {
		if (waitpid(pid, &status, WNOHANG) == pid) {
			if (WIFEXITED(status))
				return WEXITSTATUS(status);
			return 100 + WTERMSIG(status);
		}
		usleep(10000);
	}
	kill(pid, SIGKILL);
	waitpid(pid, &status, 0);
	return -1;
}

static void run(const char *title, int (*func)(void))
{
	char text[200];
	int status = in_child(func);

	if (status == 0) {
		check(title, 1);
	} else {
		snprintf(text, sizeof(text), "%s (status %d)", title, status);
		check(text, 0);
	}
}

/* --- Thread start and join --- */

static void *return_arg(void *arg)
{
	return (char *)arg + 1;
}

static int create_join(void)
{
	pthread_t t[8];
	void *result;
	int i;

	for (i = 0; i < 8; i++)
		if (pthread_create(&t[i], NULL, return_arg, (char *)NULL + i) != 0)
			return 1;
	for (i = 0; i < 8; i++) {
		if (pthread_join(t[i], &result) != 0)
			return 2;
		if (result != (char *)NULL + i + 1)
			return 3;
	}
	return 0;
}

/* --- errno --- */

static int *errno_address;
static int errno_in_thread;
static pthread_barrier_t errno_barrier;

static void *errno_thread(void *arg)
{
	errno_address = &errno;
	errno = 0;
	pthread_barrier_wait(&errno_barrier);	/* main sets its errno */
	pthread_barrier_wait(&errno_barrier);
	errno_in_thread = errno;
	return NULL;
}

/*
 * Each thread has its own errno: libc must be built with _REENTRANT, so
 * that __errno() gives the errno of the thread.
 */
static int errno_per_thread(void)
{
	pthread_t t;

	pthread_barrier_init(&errno_barrier, NULL, 2);
	if (pthread_create(&t, NULL, errno_thread, NULL) != 0)
		return 1;
	pthread_barrier_wait(&errno_barrier);
	if (errno_address == &errno)
		return 2;
	if (close(-1) != -1 || errno != EBADF)
		return 3;
	pthread_barrier_wait(&errno_barrier);
	pthread_join(t, NULL);
	/*
	 * POSIX lets a call that succeeds change errno: the park of the
	 * barrier can leave EALREADY. Only the EBADF of the main thread
	 * shows a shared errno.
	 */
	if (errno_in_thread == EBADF)
		return 4;
	return 0;
}

/* --- Mutexes --- */

static pthread_mutex_t counter_lock = PTHREAD_MUTEX_INITIALIZER;
static volatile long counter;

static void *count_thread(void *arg)
{
	long i, tmp;

	for (i = 0; i < 50000; i++) {
		pthread_mutex_lock(&counter_lock);
		tmp = counter;
		if ((i & 255) == 0)
			sched_yield();	/* give others a chance to race */
		counter = tmp + 1;
		pthread_mutex_unlock(&counter_lock);
	}
	return NULL;
}

static int mutex_counter(void)
{
	pthread_t t[NTHREADS];
	int i;

	for (i = 0; i < NTHREADS; i++)
		if (pthread_create(&t[i], NULL, count_thread, NULL) != 0)
			return 1;
	for (i = 0; i < NTHREADS; i++)
		pthread_join(t[i], NULL);
	return counter == 50000L * NTHREADS ? 0 : 2;
}

static volatile int stop_work;
static volatile long work_done;

static void *busy_thread(void *arg)
{
	while (!stop_work)
		work_done++;
	return NULL;
}

static void *lock_waiter(void *arg)
{
	pthread_mutex_lock(&counter_lock);
	pthread_mutex_unlock(&counter_lock);
	return NULL;
}

/* Run the busy thread for 'seconds', with 'waiters' threads that wait for
 * a lock that main holds. Return the work of the busy thread.
 */
static long work_with_waiters(int waiters, double seconds)
{
	pthread_t busy, w[NTHREADS];
	double end;
	int i;

	stop_work = 0;
	work_done = 0;
	pthread_mutex_lock(&counter_lock);
	for (i = 0; i < waiters; i++)
		pthread_create(&w[i], NULL, lock_waiter, NULL);
	pthread_create(&busy, NULL, busy_thread, NULL);
	end = now() + seconds;
	while (now() < end)
		usleep(20000);
	stop_work = 1;
	pthread_join(busy, NULL);
	pthread_mutex_unlock(&counter_lock);
	for (i = 0; i < waiters; i++)
		pthread_join(w[i], NULL);
	return work_done;
}

/*
 * A thread that waits for a mutex blocks in the kernel, and does not take
 * CPU time from the threads that can run. If the waiters spun, the busy
 * thread would get about a quarter of the CPU.
 */
static int waiters_do_not_spin(void)
{
	long alone, with_waiters;

	alone = work_with_waiters(0, 1.0);
	with_waiters = work_with_waiters(3, 1.0);
	printf("      work alone %ld, with 3 waiters %ld\n", alone,
	    with_waiters);
	if (alone == 0 || with_waiters < alone * 6 / 10)
		return 1;
	return 0;
}

/* --- Condition variables --- */

static pthread_mutex_t pp_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t pp_cond = PTHREAD_COND_INITIALIZER;
static int pp_turn, pp_rounds;

static void *ping_pong(void *arg)
{
	int me = (int)(long)arg;

	pthread_mutex_lock(&pp_lock);
	while (pp_rounds < 2000) {
		while (pp_turn != me && pp_rounds < 2000)
			pthread_cond_wait(&pp_cond, &pp_lock);
		pp_rounds++;
		pp_turn = !me;
		pthread_cond_broadcast(&pp_cond);
	}
	pthread_mutex_unlock(&pp_lock);
	return NULL;
}

static int cond_ping_pong(void)
{
	pthread_t a, b;

	pthread_create(&a, NULL, ping_pong, (void *)0L);
	pthread_create(&b, NULL, ping_pong, (void *)1L);
	pthread_join(a, NULL);
	pthread_join(b, NULL);
	return pp_rounds >= 2000 ? 0 : 1;
}

static int cond_timeout(void)
{
	struct timespec ts;
	double start;
	int r;

	clock_gettime(CLOCK_REALTIME, &ts);
	ts.tv_nsec += 250000000L;
	if (ts.tv_nsec >= 1000000000L) {
		ts.tv_sec++;
		ts.tv_nsec -= 1000000000L;
	}
	start = now();
	pthread_mutex_lock(&pp_lock);
	r = pthread_cond_timedwait(&pp_cond, &pp_lock, &ts);
	pthread_mutex_unlock(&pp_lock);
	if (r != ETIMEDOUT)
		return 1;
	if (now() - start < 0.2 || now() - start > 3.0)
		return 2;
	return 0;
}

/* --- Read-write locks, once, keys --- */

static pthread_rwlock_t rw = PTHREAD_RWLOCK_INITIALIZER;
static volatile int readers_in, max_readers;

/* The readers hold the lock together, on different CPUs: they change the
 * counters with atomic operations.
 */
static void *reader(void *arg)
{
	int in, max;

	pthread_rwlock_rdlock(&rw);
	in = __sync_add_and_fetch(&readers_in, 1);
	while ((max = max_readers) < in &&
	    !__sync_bool_compare_and_swap(&max_readers, max, in))
		continue;
	usleep(100000);
	__sync_sub_and_fetch(&readers_in, 1);
	pthread_rwlock_unlock(&rw);
	return NULL;
}

static int rwlock(void)
{
	pthread_t t[3];
	int i;

	for (i = 0; i < 3; i++)
		pthread_create(&t[i], NULL, reader, NULL);
	usleep(20000);
	pthread_rwlock_wrlock(&rw);	/* waits for the readers */
	if (readers_in != 0)
		return 1;
	pthread_rwlock_unlock(&rw);
	for (i = 0; i < 3; i++)
		pthread_join(t[i], NULL);
	return max_readers >= 2 ? 0 : 2;
}

static pthread_once_t once = PTHREAD_ONCE_INIT;
static volatile int once_calls;

static void once_func(void)
{
	usleep(50000);
	once_calls++;
}

static void *call_once(void *arg)
{
	pthread_once(&once, once_func);
	return NULL;
}

static int once_only(void)
{
	pthread_t t[NTHREADS];
	int i;

	for (i = 0; i < NTHREADS; i++)
		pthread_create(&t[i], NULL, call_once, NULL);
	for (i = 0; i < NTHREADS; i++)
		pthread_join(t[i], NULL);
	return once_calls == 1 ? 0 : 1;
}

static pthread_key_t key;
static volatile int destructor_calls;

static void destructor(void *value)
{
	if (value == (void *)&key)
		destructor_calls++;
}

static void *use_key(void *arg)
{
	if (pthread_getspecific(key) != NULL)
		return (void *)1;
	pthread_setspecific(key, &key);
	return pthread_getspecific(key) == &key ? NULL : (void *)2;
}

static int keys(void)
{
	pthread_t t;
	void *result;

	if (pthread_key_create(&key, destructor) != 0)
		return 1;
	pthread_setspecific(key, (void *)&once);
	pthread_create(&t, NULL, use_key, NULL);
	pthread_join(t, &result);
	if (result != NULL)
		return 2;
	if (destructor_calls != 1)
		return 3;
	return pthread_getspecific(key) == (void *)&once ? 0 : 4;
}

/* --- Semaphores --- */

static sem_t sem;

static void *sem_poster(void *arg)
{
	usleep(100000);
	sem_post(&sem);
	return NULL;
}

static int semaphores(void)
{
	struct timespec ts;
	pthread_t t;
	int value;

	if (sem_init(&sem, 0, 0) != 0)
		return 1;
	if (sem_trywait(&sem) != -1 || errno != EAGAIN)
		return 2;
	pthread_create(&t, NULL, sem_poster, NULL);
	if (sem_wait(&sem) != 0)
		return 3;
	pthread_join(t, NULL);
	clock_gettime(CLOCK_REALTIME, &ts);
	ts.tv_sec += 1;
	if (sem_timedwait(&sem, &ts) != -1 || errno != ETIMEDOUT)
		return 4;
	sem_post(&sem);
	if (sem_getvalue(&sem, &value) != 0 || value != 1)
		return 5;
	if (sem_destroy(&sem) != 0)
		return 6;
	return 0;
}

/* --- Cancellation --- */

static volatile int cleanup_calls;

static void cleanup(void *arg)
{
	cleanup_calls++;
	pthread_mutex_unlock(&pp_lock);
}

static void *wait_forever(void *arg)
{
	pthread_mutex_lock(&pp_lock);
	pthread_cleanup_push(cleanup, NULL);
	for (;;)
		pthread_cond_wait(&pp_cond, &pp_lock);
	pthread_cleanup_pop(0);
	return NULL;
}

static int cancel_cond_wait(void)
{
	pthread_t t;
	void *result;

	pthread_create(&t, NULL, wait_forever, NULL);
	usleep(100000);
	if (pthread_cancel(t) != 0)
		return 1;
	if (pthread_join(t, &result) != 0 || result != PTHREAD_CANCELED)
		return 2;
	return cleanup_calls == 1 ? 0 : 3;
}

static void *sleep_forever(void *arg)
{
	for (;;)
		sleep(1);
	return NULL;
}

/*
 * sleep() is a cancellation point. This works only if the program uses
 * the libpthread versions of the system calls: libc gives them the
 * _sys_ names and weak public names.
 */
static int cancel_sleep(void)
{
	pthread_t t;
	void *result;

	pthread_create(&t, NULL, sleep_forever, NULL);
	usleep(100000);
	if (pthread_cancel(t) != 0)
		return 1;
	if (pthread_join(t, &result) != 0 || result != PTHREAD_CANCELED)
		return 2;
	return 0;
}

/* --- Signals --- */

static volatile pthread_t handler_thread;
static volatile int handler_calls;

static void on_usr1(int sig)
{
	handler_thread = pthread_self();
	handler_calls++;
}

static void *wait_signal(void *arg)
{
	while (!handler_calls)
		usleep(10000);
	return NULL;
}

static int kill_one_thread(void)
{
	pthread_t t;

	signal(SIGUSR1, on_usr1);
	pthread_create(&t, NULL, wait_signal, NULL);
	usleep(50000);
	if (pthread_kill(t, SIGUSR1) != 0)
		return 1;
	pthread_join(t, NULL);
	if (handler_calls != 1 || !pthread_equal(handler_thread, t))
		return 2;
	return 0;
}

/* --- libc: malloc and stdio --- */

static void *malloc_thread(void *arg)
{
	unsigned seed = (unsigned)(long)arg;
	unsigned char *p[64];
	size_t size[64];
	int i, j, k;

	memset(p, 0, sizeof(p));
	for (i = 0; i < 40000; i++) {
		k = rand_r(&seed) % 64;
		if (p[k] != NULL) {
			for (j = 0; j < (int)size[k]; j++)
				if (p[k][j] != (unsigned char)(k + (long)arg))
					return (void *)1;
			free(p[k]);
		}
		size[k] = 1 + rand_r(&seed) % 2000;
		if ((p[k] = malloc(size[k])) == NULL)
			return (void *)2;
		memset(p[k], k + (long)arg, size[k]);
	}
	for (k = 0; k < 64; k++)
		free(p[k]);
	return NULL;
}

/* malloc() and free() from many threads at the same time keep the heap
 * correct.
 */
static int malloc_threads(void)
{
	pthread_t t[NTHREADS];
	void *result;
	int i, bad = 0;

	for (i = 0; i < NTHREADS; i++)
		pthread_create(&t[i], NULL, malloc_thread, (void *)(long)(i + 1));
	for (i = 0; i < NTHREADS; i++) {
		pthread_join(t[i], &result);
		bad |= result != NULL;
	}
	return bad;
}

static FILE *out;

static void *print_thread(void *arg)
{
	int i;

	for (i = 0; i < 2000; i++)
		fprintf(out, "thread %ld line %d end\n", (long)arg, i);
	return NULL;
}

/* Lines that threads print to one stream do not mix. */
static int stdio_threads(void)
{
	pthread_t t[NTHREADS];
	char line[100];
	long n;
	int i, lines = 0;

	if ((out = tmpfile()) == NULL)
		return 1;
	for (i = 0; i < NTHREADS; i++)
		pthread_create(&t[i], NULL, print_thread, (void *)(long)i);
	for (i = 0; i < NTHREADS; i++)
		pthread_join(t[i], NULL);
	rewind(out);
	while (fgets(line, sizeof(line), out) != NULL) {
		if (sscanf(line, "thread %ld line %d end\n", &n, &i) != 2 ||
		    strlen(line) < 20)
			return 2;
		lines++;
	}
	return lines == 2000 * NTHREADS ? 0 : 3;
}

/* --- Processes --- */

static int fork_with_threads(void)
{
	pthread_t t;
	pid_t pid;
	int status;

	pthread_create(&t, NULL, sleep_forever, NULL);
	if ((pid = fork()) == 0) {
		/* The child has one thread, and can make new threads. */
		_exit(create_join());
	}
	waitpid(pid, &status, 0);
	if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
		return 1;
	return 0;
}

static int exit_pipe[2];

static void *write_later(void *arg)
{
	usleep(200000);
	write(exit_pipe[1], "x", 1);
	return NULL;
}

static int main_exits_first_child(void)
{
	pthread_t t;

	pthread_create(&t, NULL, write_later, NULL);
	pthread_exit(NULL);	/* the process ends after the other thread */
}

/* After pthread_exit() in main, the other threads continue. */
static int main_exits_first(void)
{
	char c;

	pipe(exit_pipe);
	if (in_child(main_exits_first_child) != 0)
		return 1;
	close(exit_pipe[1]);
	return read(exit_pipe[0], &c, 1) == 1 ? 0 : 2;
}

static int names_and_yield(void)
{
	char name[32];

	if (pthread_setname_np(pthread_self(), "%s", (void *)"checker") != 0)
		return 1;
	if (pthread_getname_np(pthread_self(), name, sizeof(name)) != 0 ||
	    strcmp(name, "checker") != 0)
		return 2;
	return sched_yield() == 0 ? 0 : 3;
}

int main(void)
{
	run("threads start and join", create_join);
	run("each thread has its own errno", errno_per_thread);
	run("a mutex protects a counter", mutex_counter);
	run("threads that wait for a mutex do not spin", waiters_do_not_spin);
	run("condition variables wake threads", cond_ping_pong);
	run("pthread_cond_timedwait times out", cond_timeout);
	run("read-write locks", rwlock);
	run("pthread_once calls the function once", once_only);
	run("keys hold a value for each thread", keys);
	run("semaphores", semaphores);
	run("cancel a thread in pthread_cond_wait", cancel_cond_wait);
	run("cancel a thread in sleep", cancel_sleep);
	run("pthread_kill signals one thread", kill_one_thread);
	run("malloc from many threads", malloc_threads);
	run("stdio from many threads", stdio_threads);
	run("fork in a process with threads", fork_with_threads);
	run("pthread_exit in main", main_exits_first);
	run("thread names and sched_yield", names_and_yield);

	return failures ? 1 : 0;
}
