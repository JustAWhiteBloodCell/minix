#ifndef _MINIX_SRVTHREAD_H
#define _MINIX_SRVTHREAD_H

/*
 * Threads for a system service that cannot use libpthread, and a lock with an
 * exclusive and a shared mode (minix/lib/libsys/srvthread.c).
 */
#include <sys/types.h>
#include <minix/ipc.h>

#define SRV_MAX_THREADS		16
#define SRV_STACK_SHIFT		16	/* the size of a stack is 64 KB */
#define SRV_STACK_SIZE		(1UL << SRV_STACK_SHIFT)

/* All threads and the leader. The leader has the last number. */
#define SRV_NR_SLOTS		(SRV_MAX_THREADS + 1)
#define SRV_LEADER		SRV_MAX_THREADS

/*
 * Make a kernel thread that starts as '*ts' tells. Return its endpoint, or a
 * negative error. srv_thread_make() asks PM to do this.
 */
typedef int (*srv_thread_make_t)(const mess_lc_pm_thread *ts);
int srv_thread_make(const mess_lc_pm_thread *ts);

void srv_threads_start(unsigned int n, srv_thread_make_t make,
	void (*func)(void *));

void srv_park(void);
void srv_unpark(endpoint_t lid);

/* A lock that has only zeroes is free. */
struct srv_lock {
	volatile unsigned int	next_ticket;
	volatile unsigned int	serving;	/* the ticket that has the lock */
	volatile int		drainer;	/* number + 1 of the thread that
						 * waits for the end of shared
						 * mode */
	struct {
		volatile unsigned int	ticket;
		volatile int		thread;	/* number + 1 */
	} waiters[SRV_NR_SLOTS];		/* the slot of a ticket */
	struct {
		volatile int		shared;	/* has the lock in shared mode */
	} __aligned(64) threads[SRV_NR_SLOTS];
};

void srv_lock_exclusive(struct srv_lock *l);
void srv_lock_shared(struct srv_lock *l);
void srv_unlock(struct srv_lock *l);

extern uintptr_t srv_stacks;		/* the stacks, in order */
extern size_t srv_stacks_size;		/* 0 without threads */

/*
 * The number of the calling thread. All stacks are in one area, thus the address
 * of the stack frame is enough.
 */
static inline int
srv_thread_self(void)
{
	uintptr_t offset;

	offset = (uintptr_t)__builtin_frame_address(0) - srv_stacks;
	return offset < srv_stacks_size ? (int)(offset >> SRV_STACK_SHIFT) :
	    SRV_LEADER;
}

#endif /* !_MINIX_SRVTHREAD_H */
