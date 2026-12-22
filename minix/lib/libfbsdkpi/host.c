/*
 * The host part of libfbsdkpi: the services of MINIX-CS that the FreeBSD
 * part uses (see fbsdkpi_host.h). This file uses the headers of MINIX-CS.
 */
#include <sys/stat.h>
#include <sys/time.h>

#include <errno.h>
#include <fcntl.h>
#include <lwp.h>
#include <pthread.h>
#include <sched.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "fbsdkpi_host.h"

void (*fbsdkpi_host_log)(const char *buf, unsigned long len);

void
fbsdkpi_host_write(const char *buf, unsigned long len)
{
	ssize_t r;

	if (fbsdkpi_host_log != NULL) {
		fbsdkpi_host_log(buf, len);
		return;
	}
	while (len > 0) {
		r = write(STDERR_FILENO, buf, len);
		if (r <= 0)
			return;
		buf += r;
		len -= (unsigned long)r;
	}
}

int
fbsdkpi_host_read_file(const char *path, void **data, unsigned long *size)
{
	struct stat st;
	char *buf;
	ssize_t r;
	size_t done;
	int fd, error = 0;

	if ((fd = open(path, O_RDONLY | O_CLOEXEC)) < 0)
		return errno;
	if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
		close(fd);
		return EINVAL;
	}
	/* One byte more: an empty file also gives memory. */
	if ((buf = fbsdkpi_host_alloc((unsigned long)st.st_size + 1, 0)) == NULL) {
		close(fd);
		return ENOMEM;
	}
	for (done = 0; done < (size_t)st.st_size; done += (size_t)r) {
		r = read(fd, buf + done, (size_t)st.st_size - done);
		if (r <= 0) {
			error = r < 0 ? errno : EIO;
			break;
		}
	}
	close(fd);
	if (error != 0) {
		fbsdkpi_host_free(buf);
		return error;
	}
	*data = buf;
	*size = (unsigned long)st.st_size;
	return 0;
}

void
fbsdkpi_host_abort(void)
{

	abort();
}

static __thread void *self;

void *
fbsdkpi_host_get_self(void)
{

	return self;
}

void
fbsdkpi_host_set_self(void *ptr)
{

	self = ptr;
}

struct thread_start {
	void	(*func)(void *);
	void	*arg;
};

static void *
thread_main(void *arg)
{
	struct thread_start ts = *(struct thread_start *)arg;

	free(arg);
	ts.func(ts.arg);
	return NULL;
}

int
fbsdkpi_host_thread_create(void (*func)(void *), void *arg)
{
	struct thread_start *ts;
	pthread_attr_t attr;
	pthread_t thread;
	int error;

	if ((ts = malloc(sizeof(*ts))) == NULL)
		return ENOMEM;
	ts->func = func;
	ts->arg = arg;
	pthread_attr_init(&attr);
	pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
	error = pthread_create(&thread, &attr, thread_main, ts);
	pthread_attr_destroy(&attr);
	if (error != 0)
		free(ts);
	return error;
}

static pthread_mutex_t cpu_lock = PTHREAD_MUTEX_INITIALIZER;

void
fbsdkpi_host_cpu_lock(void)
{

	pthread_mutex_lock(&cpu_lock);
}

void
fbsdkpi_host_cpu_unlock(void)
{

	pthread_mutex_unlock(&cpu_lock);
}

/*
 * nanosleep(2) is a call to VFS. A file server cannot use it: all threads of
 * VFS can wait for the server. A park with a time limit is a kernel call.
 */
void
fbsdkpi_host_sleep_ns(long long ns)
{
	struct timespec now, end, len;

	len.tv_sec = ns / 1000000000LL;
	len.tv_nsec = ns % 1000000000LL;
	clock_gettime(CLOCK_MONOTONIC, &end);
	timespecadd(&end, &len, &end);
	do {
		(void)_lwp_park(CLOCK_MONOTONIC, TIMER_ABSTIME, &end, 0, NULL,
		    NULL);
		clock_gettime(CLOCK_MONOTONIC, &now);
	} while (timespeccmp(&now, &end, <));
}

unsigned long
fbsdkpi_host_phys_pages(void)
{
	long n;

	n = sysconf(_SC_PHYS_PAGES);
	return n < 0 ? 0 : (unsigned long)n;
}

int
fbsdkpi_host_getpid(void)
{

	return getpid();
}

void
fbsdkpi_host_yield(void)
{

	sched_yield();
}

void
fbsdkpi_host_thread_exit(void)
{

	pthread_exit(NULL);
}

static struct timespec start;

long long
fbsdkpi_host_uptime_ns(void)
{
	struct timespec now;

	clock_gettime(CLOCK_MONOTONIC, &now);
	return (long long)(now.tv_sec - start.tv_sec) * 1000000000LL +
	    (now.tv_nsec - start.tv_nsec);
}

long long
fbsdkpi_host_realtime_ns(void)
{
	struct timespec now;

	clock_gettime(CLOCK_REALTIME, &now);
	return (long long)now.tv_sec * 1000000000LL + now.tv_nsec;
}

#define WQ_TABLES	2
#define WQ_BUCKETS	64		/* a power of 2 */

struct wq_bucket {
	pthread_mutex_t	lock;
	pthread_cond_t	cv;
};

static struct wq_bucket wq[WQ_TABLES][WQ_BUCKETS];
static pthread_once_t wq_once = PTHREAD_ONCE_INIT;

static void
wq_init(void)
{
	pthread_condattr_t attr;
	int t, b;

	clock_gettime(CLOCK_MONOTONIC, &start);
	pthread_condattr_init(&attr);
	pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);
	for (t = 0; t < WQ_TABLES; t++) {
		for (b = 0; b < WQ_BUCKETS; b++) {
			pthread_mutex_init(&wq[t][b].lock, NULL);
			pthread_cond_init(&wq[t][b].cv, &attr);
		}
	}
	pthread_condattr_destroy(&attr);
}

/* A constructor makes the tables before main() and before other threads
 * exist; pthread_once() covers a call from a different constructor.
 */
static void __attribute__((__constructor__))
wq_start(void)
{

	pthread_once(&wq_once, wq_init);
}

static struct wq_bucket *
wq_bucket(int table, const volatile void *chan)
{
	uintptr_t a = (uintptr_t)chan;

	pthread_once(&wq_once, wq_init);
	a ^= a >> 6;
	a ^= a >> 12;
	return &wq[table][a & (WQ_BUCKETS - 1)];
}

void
fbsdkpi_host_wq_lock(int table, const volatile void *chan)
{

	pthread_mutex_lock(&wq_bucket(table, chan)->lock);
}

void
fbsdkpi_host_wq_unlock(int table, const volatile void *chan)
{

	pthread_mutex_unlock(&wq_bucket(table, chan)->lock);
}

int
fbsdkpi_host_wq_wait(int table, const volatile void *chan, long long ns)
{
	struct wq_bucket *b = wq_bucket(table, chan);
	struct timespec ts;

	if (ns <= 0) {
		pthread_cond_wait(&b->cv, &b->lock);
		return 0;
	}
	clock_gettime(CLOCK_MONOTONIC, &ts);
	ts.tv_sec += (time_t)(ns / 1000000000LL);
	ts.tv_nsec += (long)(ns % 1000000000LL);
	if (ts.tv_nsec >= 1000000000L) {
		ts.tv_sec++;
		ts.tv_nsec -= 1000000000L;
	}
	return pthread_cond_timedwait(&b->cv, &b->lock, &ts) == ETIMEDOUT;
}

void
fbsdkpi_host_wq_wake(int table, const volatile void *chan)
{

	pthread_cond_broadcast(&wq_bucket(table, chan)->cv);
}
