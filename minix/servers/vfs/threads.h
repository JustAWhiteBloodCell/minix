#ifndef __VFS_WORKERS_H__
#define __VFS_WORKERS_H__

/*
 * The threads of VFS (threads.c).
 *
 * On amd64 the threads are kernel threads. A thread runs VFS code only while
 * it holds the VFS lock, in one of two modes:
 *
 * - Exclusive mode: no other thread runs VFS code. The thread releases the
 *   lock only when it waits: in mutex_lock(), cond_wait(), thread_yield() and
 *   thread_leave(). Thus the state of VFS changes only at these points, as
 *   with the cooperative threads of libmthread.
 * - Shared mode: other threads in shared mode run VFS code at the same time,
 *   on other CPUs. No thread is in exclusive mode. A thread in shared mode
 *   changes only its own state, the objects that it has locked (a process, a
 *   file descriptor table, a vnode, a filp), counters with atomic
 *   operations, and tables between busy_enter() and busy_leave(). It can read
 *   all state that only threads in exclusive mode change.
 *
 * The calls that can run in shared mode are in worker_call_shared(). Such a
 * call changes to exclusive mode (thread_exclusive()) before it does work
 * that shared mode does not permit. This change is a point where other
 * threads can change the state of VFS, as a wait is.
 *
 * Each thread has its own 'self', 'fp', 'err_code', 'm_in' and 'taker'
 * (glo.h).
 *
 * The mutexes and condition variables give the same results as those of
 * libmthread: mutex_lock() and mutex_trylock() give -EDEADLK if the caller
 * has the mutex, mutex_trylock() gives -EBUSY if another thread has it, and a
 * signal without a waiting thread has no effect.
 *
 * On the other architectures the threads are those of libmthread.
 */

#ifdef __x86_64__
#define VFS_KERNEL_THREADS 1
#endif

/* A reply that waits to go (reply() in main.c). */
struct reply_slot {
  endpoint_t rs_dest;			/* NONE: no reply */
  message rs_msg;
};

#ifdef VFS_KERNEL_THREADS

struct vthread;

struct vwait {				/* the threads that wait, in order */
  struct vthread *vw_head;
};

typedef struct {
  struct vthread *m_owner;		/* the thread that has the mutex */
  struct vwait m_wait;
} mutex_t;

typedef struct {
  struct vwait c_wait;
} cond_t;

struct fproc;
struct worker_thread;

/* A round of a loop that waits for another CPU. */
#define cpu_pause()	__asm volatile("pause")

/* 'vt_shared' has its own cache line: each other thread that takes the lock
 * in exclusive mode reads it.
 */
struct vthread {
  volatile int vt_shared __aligned(64);	/* the thread is in shared mode */
  volatile endpoint_t vt_lid __aligned(64); /* the thread ID (its endpoint) */
  volatile int vt_blocked;		/* the thread waits in a struct vwait */
  int vt_worker;			/* a worker (not the main thread) */
  struct vthread *vt_next;		/* next in a struct vwait */
  struct worker_thread *vt_self;	/* the state of the thread (glo.h) */
  struct fproc *vt_fp;
  int vt_err_code;
  message vt_m_in;			/* the message that the thread handles */
  struct worker_thread *vt_taker;	/* 'taker' of the thread */
  struct reply_slot vt_reply;		/* the reply of the thread */
  volatile int vt_msg_waits;		/* the thread parks in msg_wait() */
  volatile unsigned vt_msg_until;	/* until this message is the first */
};

/* The stacks of the workers, with a size that is a power of 2. */
#define TH_STACKSIZE	(64 * 1024)
extern char thread_stacks[NR_WTHREADS][TH_STACKSIZE];
extern struct vthread *thread_table[NR_WTHREADS];
extern struct vthread thread_main;

static inline struct vthread *thread_cur(void)
{
/* The current thread, from its stack pointer. */
  size_t off = (uintptr_t) __builtin_frame_address(0) -
	(uintptr_t) thread_stacks;

  if (off < sizeof(thread_stacks))
	return thread_table[off / TH_STACKSIZE];
  return &thread_main;
}

int mutex_init(mutex_t *m, void *attr);
int mutex_destroy(mutex_t *m);
int mutex_lock(mutex_t *m);
int mutex_trylock(mutex_t *m);
int mutex_unlock(mutex_t *m);
int mutex_has_waiters(mutex_t *m);

int cond_init(cond_t *c, void *attr);
int cond_destroy(cond_t *c);
int cond_wait(cond_t *c, mutex_t *m);
int cond_signal(cond_t *c);

#else /* !VFS_KERNEL_THREADS */

#include <minix/mthread.h>

#define cpu_pause()	((void) 0)

#define mutex_t		mthread_mutex_t
#define cond_t		mthread_cond_t

#define mutex_init	mthread_mutex_init
#define mutex_destroy	mthread_mutex_destroy
#define mutex_lock	mthread_mutex_lock
#define mutex_trylock	mthread_mutex_trylock
#define mutex_unlock	mthread_mutex_unlock
#define mutex_has_waiters(m)	0

#define cond_init	mthread_cond_init
#define cond_destroy	mthread_cond_destroy
#define cond_wait	mthread_cond_wait
#define cond_signal	mthread_cond_signal

struct vthread {
  mthread_thread_t vt_tid;
};

#endif /* VFS_KERNEL_THREADS */

typedef int thread_t;			/* the number of a worker thread */

void thread_init_main(void);
int thread_start(struct vthread *vt, void *(*func)(void *), void *arg);
void thread_end(void);
void thread_yield(void);
void thread_release(void);
void thread_acquire(int status);
void thread_msg_handled(int status);
int cond_wait_pool(cond_t *c, mutex_t *m, message *msg, int *status);
int thread_is_shared(void);
int thread_exclusive(void);
int thread_leave(void);
void thread_enter(int shared);
void busy_enter(volatile int *busy);
void busy_leave(volatile int *busy);
thread_t thread_id(void);
struct reply_slot *thread_reply_slot(void);

struct worker_thread {
  thread_t w_tid;
  struct vthread w_vt;
  mutex_t w_event_mutex;
  cond_t w_event;
  struct fproc *w_fp;
  message w_m_in;
  message w_m_out;
  int w_err_code;
  message *w_sendrec;
  message *w_drv_sendrec;
  endpoint_t w_task;
  struct vmnt *w_vmnt;		/* the mount of the request in 'w_sendrec', or
				 * NULL for a request to VM */
  endpoint_t w_fs_task;		/* the file system that the worker calls with
				 * SENDREC, or NONE */
  struct dmap *w_dmap;
  struct worker_thread *w_next;
  int w_at_call;		/* the call came in a VFS_AT request */
  struct vnode *w_at_dir[2];	/* start directories of a VFS_AT call */
  int w_at_flags;		/* AT_ flags of a VFS_AT call */
};

#endif
