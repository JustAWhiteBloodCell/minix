/*
 * The threads of a file server, and their lock.
 *
 * The threads are kernel threads that PM makes (PM_THREAD_CREATE). They do not
 * use libpthread: libpthread needs the full C library, whose start calls VFS,
 * and VFS waits for the file server of the boot image. A thread waits with the
 * park call of the kernel, and another thread ends the wait with the unpark
 * call. An unpark before the park ends the next park at once, thus a wake-up
 * cannot get lost. An unpark can also come too late: each wait tests its
 * condition again.
 *
 * The lock works as the VFS lock (minix/servers/vfs/threads.c). Exclusive mode is
 * a ticket lock. Shared mode is a flag of each thread: threads in shared mode
 * write no common cache line. A thread sets its flag and then tests that no
 * thread has or wants a ticket. A thread that wants exclusive mode takes a ticket
 * and then waits until all flags are clear. One of the two sees the change of the
 * other. If a thread has or wants a ticket, a thread that wants shared mode takes
 * a ticket too, sets its flag when it has the lock, and gives the lock to the
 * next ticket at once. Thus the threads get the lock in the order of their
 * tickets.
 */
#include "fsdriver.h"
#include <minix/ipc.h>

/* The rounds that a thread waits on its CPU before it parks. */
#define SPINS		1000

/* A thread has a path (PATH_MAX) and a block of directory entries on its stack. */
#define STACK_SIZE	(64 * 1024)

/* All threads and the leader. */
#define NR_SLOTS	(FSDRIVER_MAX_THREADS + 1)

static struct fs_thread {
	volatile endpoint_t	lid;
	volatile int		shared;	/* has the lock in shared mode */
} __aligned(64) threads[NR_SLOTS];	/* the leader is the last one */
#define LEADER		(&threads[FSDRIVER_MAX_THREADS])

static char *stacks;			/* one for each thread, in order */
static unsigned int nr_threads;

static volatile unsigned int next_ticket;
static volatile unsigned int serving;	/* the ticket that has the lock */
static struct {
	volatile unsigned int		ticket;
	struct fs_thread *volatile	thread;
} waiters[NR_SLOTS];			/* the slot of a ticket */
static struct fs_thread *volatile drainer; /* waits for the end of shared mode */

static struct {				/* the arguments of a new thread */
	void	(*volatile func)(void *);
	void	*arg;
} start;

static struct fs_thread *
self(void)
{
	char here;
	size_t n;

	/* The stacks are in one area: the address of a variable is enough. */
	n = ((uintptr_t)&here - (uintptr_t)stacks) / STACK_SIZE;
	if (stacks != NULL && (uintptr_t)&here >= (uintptr_t)stacks &&
	    n < nr_threads)
		return &threads[n];
	return LEADER;
}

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
fsdriver_park(void)
{
	int r;

	if ((r = _ipc_park(NONE, NULL)) != OK && r != EALREADY && r != EINTR)
		panic("fsdriver: park failed: %d", r);
}

void
fsdriver_unpark(endpoint_t lid)
{

	(void)_ipc_unpark(lid, NULL);
}

endpoint_t
fsdriver_thread_self(void)
{

	return self()->lid;
}

static void
ticket_wait(struct fs_thread *t, unsigned int ticket)
{
	int i;

	for (i = 0; i < SPINS && serving != ticket; i++)
		cpu_pause();
	if (serving != ticket) {
		/*
		 * ticket_next() changes 'serving' and then reads the slot; this
		 * thread writes the slot and then reads 'serving'.
		 */
		waiters[ticket % NR_SLOTS].thread = t;
		__sync_synchronize();
		waiters[ticket % NR_SLOTS].ticket = ticket;
		__sync_synchronize();
		while (serving != ticket)
			fsdriver_park();
	}
	__sync_synchronize();
}

static void
ticket_next(void)
{
	unsigned int next = serving + 1;

	__sync_synchronize();
	serving = next;
	__sync_synchronize();
	if (waiters[next % NR_SLOTS].ticket == next &&
	    waiters[next % NR_SLOTS].thread != NULL)
		fsdriver_unpark(waiters[next % NR_SLOTS].thread->lid);
}

static void
shared_end(struct fs_thread *t)
{
	struct fs_thread *d;

	__sync_synchronize();
	t->shared = FALSE;
	__sync_synchronize();
	if ((d = drainer) != NULL)
		fsdriver_unpark(d->lid);
}

void
fsdriver_lock_shared(void)
{
	struct fs_thread *t = self();

	if (next_ticket == serving) {
		t->shared = TRUE;
		__sync_synchronize();
		if (next_ticket == serving)
			return;
		shared_end(t);
	}
	ticket_wait(t, __sync_fetch_and_add(&next_ticket, 1));
	t->shared = TRUE;
	ticket_next();
}

void
fsdriver_lock_exclusive(void)
{
	struct fs_thread *u, *t = self();
	int i;

	ticket_wait(t, __sync_fetch_and_add(&next_ticket, 1));
	for (u = threads; u < &threads[NR_SLOTS]; u++) {
		for (i = 0; i < SPINS && u->shared; i++)
			cpu_pause();
		if (!u->shared)
			continue;
		/* shared_end() clears the flag and then reads 'drainer'. */
		drainer = t;
		__sync_synchronize();
		while (u->shared)
			fsdriver_park();
		drainer = NULL;
	}
	__sync_synchronize();
}

void
fsdriver_unlock(void)
{
	struct fs_thread *t = self();

	if (t->shared)
		shared_end(t);
	else
		ticket_next();
}

/* The first function of a new thread. */
static void __dead
thread_entry(void)
{
	void (*func)(void *) = start.func;
	void *arg = start.arg;

	__sync_synchronize();
	start.func = NULL;	/* thread_start() can continue */
	func(arg);
	panic("fsdriver: a thread returned");
}

/*
 * Start 'n' threads that call 'func' with their number. Only the leader calls
 * this function, one time.
 */
void
fsdriver_threads_start(unsigned int n, void (*func)(void *))
{
	message m;
	uintptr_t sp;
	unsigned int i;
	int r;

	assert(stacks == NULL && n <= FSDRIVER_MAX_THREADS);

	LEADER->lid = sef_self();
	stacks = mmap(NULL, n * STACK_SIZE, PROT_READ | PROT_WRITE,
	    MAP_ANON | MAP_PRIVATE | MAP_PREALLOC, -1, 0);
	if (stacks == MAP_FAILED)
		panic("fsdriver: no memory for the stacks of the threads");
	nr_threads = n;

	for (i = 0; i < n; i++) {
		/*
		 * The thread starts with a return address of 0 on its stack, at
		 * the alignment of a function call.
		 */
		sp = (uintptr_t)stacks + (i + 1) * STACK_SIZE;
		sp -= sizeof(uintptr_t);
		*(uintptr_t *)sp = 0;

		start.arg = (void *)(uintptr_t)i;
		start.func = func;
		__sync_synchronize();

		memset(&m, 0, sizeof(m));
		m.m_lc_pm_thread.entry = (vir_bytes)thread_entry;
		m.m_lc_pm_thread.stack = (vir_bytes)sp;
		m.m_lc_pm_thread.lid = (vir_bytes)&threads[i].lid;
		if ((r = _taskcall(PM_PROC_NR, PM_THREAD_CREATE, &m)) < 0)
			panic("fsdriver: PM cannot make a thread: %d", r);
		threads[i].lid = r;
		while (start.func != NULL)
			cpu_pause();
	}
}
