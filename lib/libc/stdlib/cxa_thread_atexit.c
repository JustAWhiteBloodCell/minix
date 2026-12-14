/*
 * __cxa_thread_atexit(3): the destructors of C++ thread_local objects.
 *
 * The compiler calls __cxa_thread_atexit() when it constructs a thread_local
 * object with a destructor. Each thread keeps a list of these destructors.
 * pthread_exit(3) and exit(3) call __cxa_thread_run_atexit(), which calls
 * the destructors of the calling thread in the reverse order of
 * registration. A destructor can register a new destructor; it runs too.
 */
#include <sys/cdefs.h>
#include <sys/queue.h>

#include <stdlib.h>

#include "atexit.h"

struct thread_dtor {
	SLIST_ENTRY(thread_dtor) link;
	void (*func)(void *);
	void *obj;
};

static __thread SLIST_HEAD(, thread_dtor) thread_dtors =
    SLIST_HEAD_INITIALIZER(thread_dtors);

/*
 * Register func(obj) for the exit of the calling thread. The shared object
 * of the destructor ('dso') is not used: dlclose(3) of an object with
 * registered destructors is not detected.
 */
int
__cxa_thread_atexit(void (*func)(void *), void *obj, void *dso)
{
	struct thread_dtor *d;

	if ((d = malloc(sizeof(*d))) == NULL)
		return -1;
	d->func = func;
	d->obj = obj;
	SLIST_INSERT_HEAD(&thread_dtors, d, link);
	return 0;
}

void
__cxa_thread_run_atexit(void)
{
	struct thread_dtor *d;

	while ((d = SLIST_FIRST(&thread_dtors)) != NULL) {
		SLIST_REMOVE_HEAD(&thread_dtors, link);
		(*d->func)(d->obj);
		free(d);
	}
}
