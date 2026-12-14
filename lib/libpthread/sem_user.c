/*
 * POSIX semaphores in user space, for systems without kernel semaphores.
 *
 * A semaphore is a counter with a mutex and a condition variable. Only
 * semaphores for the threads of one process are available: sem_init() with
 * a nonzero 'pshared' and the named semaphores (sem_open()) fail with
 * ENOSYS.
 */

#include <sys/cdefs.h>

#include <errno.h>
#include <limits.h>
#include <semaphore.h>
#include <stdlib.h>

#include "pthread.h"

struct _sem_st {
	unsigned int	sem_magic;
#define	SEM_MAGIC	0x90af0422U

	pthread_mutex_t	sem_lock;
	pthread_cond_t	sem_cond;
	unsigned int	sem_value;
	unsigned int	sem_waiters;
};

static int
sem_check(sem_t *sem)
{

	if (sem == NULL || *sem == NULL || (*sem)->sem_magic != SEM_MAGIC) {
		errno = EINVAL;
		return -1;
	}
	return 0;
}

int
sem_init(sem_t *sem, int pshared, unsigned int value)
{
	struct _sem_st *s;

	if (pshared != 0) {
		errno = ENOSYS;
		return -1;
	}
	if (value > SEM_VALUE_MAX) {
		errno = EINVAL;
		return -1;
	}
	if ((s = malloc(sizeof(*s))) == NULL) {
		errno = ENOSPC;
		return -1;
	}

	s->sem_magic = SEM_MAGIC;
	pthread_mutex_init(&s->sem_lock, NULL);
	pthread_cond_init(&s->sem_cond, NULL);
	s->sem_value = value;
	s->sem_waiters = 0;
	*sem = s;
	return 0;
}

int
sem_destroy(sem_t *sem)
{
	struct _sem_st *s;

	if (sem_check(sem) != 0)
		return -1;
	s = *sem;

	pthread_mutex_lock(&s->sem_lock);
	if (s->sem_waiters > 0) {
		pthread_mutex_unlock(&s->sem_lock);
		errno = EBUSY;
		return -1;
	}
	s->sem_magic = 0;
	pthread_mutex_unlock(&s->sem_lock);

	pthread_cond_destroy(&s->sem_cond);
	pthread_mutex_destroy(&s->sem_lock);
	free(s);
	return 0;
}

/* A cancelled waiter stops waiting and gives back the mutex. */
static void
sem_cancel(void *arg)
{
	struct _sem_st *s = arg;

	s->sem_waiters--;
	pthread_mutex_unlock(&s->sem_lock);
}

/*
 * Decrement the semaphore. Wait until the value is more than zero, or until
 * the time 'abstime' comes, if it is not NULL.
 */
static int
sem_down(sem_t *sem, const struct timespec *abstime)
{
	struct _sem_st *s;
	int error;

	if (sem_check(sem) != 0)
		return -1;
	s = *sem;

	pthread_testcancel();
	pthread_mutex_lock(&s->sem_lock);
	s->sem_waiters++;
	pthread_cleanup_push(sem_cancel, s);
	error = 0;
	while (s->sem_value == 0 && error == 0) {
		if (abstime == NULL)
			error = pthread_cond_wait(&s->sem_cond, &s->sem_lock);
		else
			error = pthread_cond_timedwait(&s->sem_cond,
			    &s->sem_lock, abstime);
	}
	if (error == 0)
		s->sem_value--;
	pthread_cleanup_pop(1);

	if (error != 0) {
		errno = error;
		return -1;
	}
	return 0;
}

int
sem_wait(sem_t *sem)
{

	return sem_down(sem, NULL);
}

int
sem_timedwait(sem_t *sem, const struct timespec * __restrict abstime)
{

	if (abstime == NULL || abstime->tv_nsec < 0 ||
	    abstime->tv_nsec >= 1000000000L) {
		errno = EINVAL;
		return -1;
	}
	return sem_down(sem, abstime);
}

int
sem_trywait(sem_t *sem)
{
	struct _sem_st *s;
	int r;

	if (sem_check(sem) != 0)
		return -1;
	s = *sem;

	pthread_mutex_lock(&s->sem_lock);
	if (s->sem_value > 0) {
		s->sem_value--;
		r = 0;
	} else {
		errno = EAGAIN;
		r = -1;
	}
	pthread_mutex_unlock(&s->sem_lock);
	return r;
}

int
sem_post(sem_t *sem)
{
	struct _sem_st *s;

	if (sem_check(sem) != 0)
		return -1;
	s = *sem;

	pthread_mutex_lock(&s->sem_lock);
	if (s->sem_value == SEM_VALUE_MAX) {
		pthread_mutex_unlock(&s->sem_lock);
		errno = EOVERFLOW;
		return -1;
	}
	s->sem_value++;
	if (s->sem_waiters > 0)
		pthread_cond_signal(&s->sem_cond);
	pthread_mutex_unlock(&s->sem_lock);
	return 0;
}

int
sem_getvalue(sem_t * __restrict sem, int * __restrict sval)
{
	struct _sem_st *s;

	if (sem_check(sem) != 0)
		return -1;
	s = *sem;

	pthread_mutex_lock(&s->sem_lock);
	*sval = (int)s->sem_value;
	pthread_mutex_unlock(&s->sem_lock);
	return 0;
}

sem_t *
sem_open(const char *name, int oflag, ...)
{

	errno = ENOSYS;
	return SEM_FAILED;
}

int
sem_close(sem_t *sem)
{

	errno = ENOSYS;
	return -1;
}

int
sem_unlink(const char *name)
{

	errno = ENOSYS;
	return -1;
}
