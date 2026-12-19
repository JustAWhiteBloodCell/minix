/*
 * The interface between the two parts of libfbsdkpi.
 *
 * The FreeBSD part is compiled with the FreeBSD kernel headers. The host
 * part is compiled with the headers of MINIX-CS and uses libc and POSIX
 * threads. The two sets of headers do not agree on many types, thus this
 * interface uses only the basic C types.
 */
#ifndef _FBSDKPI_HOST_H_
#define _FBSDKPI_HOST_H_

/* Memory of the process. */
void	*fbsdkpi_host_alloc(unsigned long size, int zero);
void	*fbsdkpi_host_realloc(void *ptr, unsigned long size);
void	 fbsdkpi_host_free(void *ptr);

/* Console output (standard error) and the end of the process. */
void	 fbsdkpi_host_write(const char *buf, unsigned long len);
void	 fbsdkpi_host_abort(void) __attribute__((__noreturn__));

/* A pointer for each thread: the FreeBSD part keeps its struct thread
 * there.
 */
void	*fbsdkpi_host_get_self(void);
void	 fbsdkpi_host_set_self(void *ptr);

/* Threads: a new detached thread runs func(arg); 0 or an error number. */
int	 fbsdkpi_host_thread_create(void (*func)(void *), void *arg);
void	 fbsdkpi_host_thread_exit(void) __attribute__((__noreturn__));

/* The time since the start of the process, in nanoseconds. */
long long fbsdkpi_host_uptime_ns(void);

/*
 * Wait queues. A wait queue is a hash table of buckets with a mutex and a
 * condition variable. A channel is an address that selects a bucket.
 * A thread locks the bucket of a channel, examines the state that the
 * channel stands for, and waits; a different thread changes the state,
 * and wakes up the channel with the bucket locked. A wakeup wakes up all
 * the threads of the bucket, thus a thread must examine the state again
 * after it wakes up.
 *
 * There is one table for the contention of the mutexes and one table for
 * sleep(9), thus a thread can release a mutex while it holds the bucket
 * of a sleep channel.
 */
#define FBSDKPI_WQ_LOCK		0	/* contention of mutexes */
#define FBSDKPI_WQ_SLEEP	1	/* sleep(9) and wakeup(9) */

void	 fbsdkpi_host_wq_lock(int table, const volatile void *chan);
void	 fbsdkpi_host_wq_unlock(int table, const volatile void *chan);
/* Wait with the bucket locked; ns <= 0: no time limit. Gives 1 at the
 * time limit, else 0.
 */
int	 fbsdkpi_host_wq_wait(int table, const volatile void *chan,
	    long long ns);
void	 fbsdkpi_host_wq_wake(int table, const volatile void *chan);

#endif /* !_FBSDKPI_HOST_H_ */
