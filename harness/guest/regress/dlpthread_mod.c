/*
 * The module of dlpthread_yield.c. It is linked with libpthread, as the
 * intel driver of Xorg is.
 */
#include <pthread.h>
#include <sched.h>

int	mod_yield(int);

/* Call sched_yield() 'count' times. Give 0 if all calls gave 0. */
int
mod_yield(int count)
{
	int i, error = 0;

	/* A reference to libpthread, so that the linker keeps it. */
	if (pthread_self() == NULL)
		error = 1;
	for (i = 0; i < count; i++)
		if (sched_yield() != 0)
			error = 1;
	return error;
}
