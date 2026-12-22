/*
 * Threads for a system service that cannot use libpthread, and their lock.
 *
 * libpthread needs the full C library, whose start calls VFS. A service that VFS
 * waits for at that time (PM, the file server of the boot image) cannot use it.
 * A thread waits with the park call of the kernel, and another thread ends the
 * wait with the unpark call. An unpark before the park ends the next park at
 * once, thus a wake-up cannot get lost. An unpark can also come too late: each
 * wait tests its condition again.
 *
 * The lock works as the VFS lock (minix/servers/vfs/threads.c). Exclusive mode is
 * a ticket lock. Shared mode is a flag of each thread: threads in shared mode
 * write no common cache line. A thread sets its flag and then tests that no
 * thread has or wants a ticket. A thread that wants exclusive mode takes a ticket
 * and then waits until all flags are clear. One of the two sees the change of the
 * other. If a thread has or wants a ticket, a thread that wants shared mode takes
 * a ticket too, sets its flag when it has the lock, and gives the lock to the
 * next ticket at once. Thus the threads get the lock in the order of their
 * tickets. A thread that has the lock cannot take it again.
 */
#include "syslib.h"
#include <sys/mman.h>
#include <assert.h>
#include <errno.h>
#include <string.h>
#include <minix/callnr.h>
#include <minix/sef.h>
#include <minix/srvthread.h>
#include <minix/sysutil.h>

/* The rounds that a thread waits on its CPU before it parks. */
#define SPINS		1000

uintptr_t srv_stacks;
size_t srv_stacks_size;

static volatile endpoint_t lids[SRV_NR_SLOTS];

static struct {				/* the arguments of a new thread */
	void	(*volatile func)(void *);
	void	*arg;
} start;

static inline void
cpu_pause(void)
{
#if defined(__i386__) || defined(__x86_64__)
	__asm volatile("pause");
#else
	__sync_synchronize();
#endif
}

void
srv_park(void)
{
	int r;

	if ((r = _ipc_park(NONE, NULL)) != OK && r != EALREADY && r != EINTR)
		panic("srvthread: park failed: %d", r);
}

void
srv_unpark(endpoint_t lid)
{

	(void)_ipc_unpark(lid, NULL);
}

static void
ticket_wait(struct srv_lock *l, int self, unsigned int ticket)
{
	int i;

	for (i = 0; i < SPINS && l->serving != ticket; i++)
		cpu_pause();
	if (l->serving != ticket) {
		/*
		 * ticket_next() changes 'serving' and then reads the slot; this
		 * thread writes the slot and then reads 'serving'.
		 */
		l->waiters[ticket % SRV_NR_SLOTS].thread = self + 1;
		__sync_synchronize();
		l->waiters[ticket % SRV_NR_SLOTS].ticket = ticket;
		__sync_synchronize();
		while (l->serving != ticket)
			srv_park();
	}
	__sync_synchronize();
}

static void
ticket_next(struct srv_lock *l)
{
	unsigned int next = l->serving + 1;
	int thread;

	__sync_synchronize();
	l->serving = next;
	__sync_synchronize();
	if (l->waiters[next % SRV_NR_SLOTS].ticket == next &&
	    (thread = l->waiters[next % SRV_NR_SLOTS].thread) != 0)
		srv_unpark(lids[thread - 1]);
}

static void
shared_end(struct srv_lock *l, int self)
{
	int drainer;

	__sync_synchronize();
	l->threads[self].shared = FALSE;
	__sync_synchronize();
	if ((drainer = l->drainer) != 0)
		srv_unpark(lids[drainer - 1]);
}

void
srv_lock_shared(struct srv_lock *l)
{
	int self = srv_thread_self();

	if (l->next_ticket == l->serving) {
		l->threads[self].shared = TRUE;
		__sync_synchronize();
		if (l->next_ticket == l->serving)
			return;
		shared_end(l, self);
	}
	ticket_wait(l, self, __sync_fetch_and_add(&l->next_ticket, 1));
	l->threads[self].shared = TRUE;
	ticket_next(l);
}

void
srv_lock_exclusive(struct srv_lock *l)
{
	int i, t, self = srv_thread_self();

	ticket_wait(l, self, __sync_fetch_and_add(&l->next_ticket, 1));
	for (t = 0; t < SRV_NR_SLOTS; t++) {
		for (i = 0; i < SPINS && l->threads[t].shared; i++)
			cpu_pause();
		if (!l->threads[t].shared)
			continue;
		/* shared_end() clears the flag and then reads 'drainer'. */
		l->drainer = self + 1;
		__sync_synchronize();
		while (l->threads[t].shared)
			srv_park();
		l->drainer = 0;
	}
	__sync_synchronize();
}

void
srv_unlock(struct srv_lock *l)
{
	int self = srv_thread_self();

	if (l->threads[self].shared)
		shared_end(l, self);
	else
		ticket_next(l);
}

int
srv_thread_make(const mess_lc_pm_thread *ts)
{
	message m;

	memset(&m, 0, sizeof(m));
	m.m_lc_pm_thread = *ts;
	return _taskcall(PM_PROC_NR, PM_THREAD_CREATE, &m);
}

/* The first function of a new thread. */
static void __dead
thread_entry(void)
{
	void (*func)(void *) = start.func;
	void *arg = start.arg;

	__sync_synchronize();
	start.func = NULL;	/* srv_threads_start() can continue */
	func(arg);
	panic("srvthread: a thread returned");
}

/*
 * Start 'n' threads that call 'func' with their number. Only the leader calls
 * this function, one time.
 */
void
srv_threads_start(unsigned int n, srv_thread_make_t make,
	void (*func)(void *))
{
	mess_lc_pm_thread ts;
	uintptr_t sp;
	void *stacks;
	unsigned int i;
	int r;

	assert(srv_stacks_size == 0 && n > 0 && n <= SRV_MAX_THREADS);

	lids[SRV_LEADER] = sef_self();
	stacks = mmap(NULL, n * SRV_STACK_SIZE, PROT_READ | PROT_WRITE,
	    MAP_ANON | MAP_PRIVATE | MAP_PREALLOC, -1, 0);
	if (stacks == MAP_FAILED)
		panic("srvthread: no memory for the stacks of the threads");
	srv_stacks = (uintptr_t)stacks;
	srv_stacks_size = n * SRV_STACK_SIZE;

	for (i = 0; i < n; i++) {
		/*
		 * The thread starts with a return address of 0 on its stack, at
		 * the alignment of a function call.
		 */
		sp = srv_stacks + (i + 1) * SRV_STACK_SIZE;
		sp -= sizeof(uintptr_t);
		*(uintptr_t *)sp = 0;

		start.arg = (void *)(uintptr_t)i;
		start.func = func;
		__sync_synchronize();

		memset(&ts, 0, sizeof(ts));
		ts.entry = (vir_bytes)thread_entry;
		ts.stack = (vir_bytes)sp;
		ts.lid = (vir_bytes)&lids[i];
		if ((r = make(&ts)) < 0)
			panic("srvthread: cannot make a thread: %d", r);
		lids[i] = r;
		while (start.func != NULL)
			cpu_pause();
	}
}
