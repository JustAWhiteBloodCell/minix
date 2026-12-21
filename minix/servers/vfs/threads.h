#ifndef __VFS_WORKERS_H__
#define __VFS_WORKERS_H__

/*
 * The threads of VFS (threads.c).
 *
 * On amd64 the threads are kernel threads. A thread runs VFS code only while
 * it holds the VFS lock, and it releases the lock only when it waits: in
 * mutex_lock(), cond_wait() and thread_yield(). Thus only one thread runs VFS
 * code at a time, and a thread changes to another thread only at these
 * points, as with the cooperative threads of libmthread. The global variables
 * of the current thread ('self', 'fp', 'err_code', 'm_in', 'taker') are
 * saved and restored at these points: the main thread and the idle workers
 * receive messages, thus another thread can put a new message in 'm_in'
 * while a thread that handles a message waits.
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

struct vthread {
  volatile endpoint_t vt_lid;		/* the thread ID (its endpoint) */
  volatile int vt_blocked;		/* the thread waits in a struct vwait */
  int vt_worker;			/* a worker (not the main thread) */
  struct vthread *vt_next;		/* next in a struct vwait */
  struct vthread *vt_lock_next;		/* next that waits for the VFS lock */
  struct worker_thread *vt_self;	/* the saved globals of the thread */
  struct fproc *vt_fp;
  int vt_err_code;
  message vt_m_in;			/* the message that the thread handles */
  struct worker_thread *vt_taker;	/* 'taker' of the thread */
  struct reply_slot vt_reply;		/* the reply of the thread */
};

int mutex_init(mutex_t *m, void *attr);
int mutex_destroy(mutex_t *m);
int mutex_lock(mutex_t *m);
int mutex_trylock(mutex_t *m);
int mutex_unlock(mutex_t *m);

int cond_init(cond_t *c, void *attr);
int cond_destroy(cond_t *c);
int cond_wait(cond_t *c, mutex_t *m);
int cond_signal(cond_t *c);

#else /* !VFS_KERNEL_THREADS */

#include <minix/mthread.h>

#define mutex_t		mthread_mutex_t
#define cond_t		mthread_cond_t

#define mutex_init	mthread_mutex_init
#define mutex_destroy	mthread_mutex_destroy
#define mutex_lock	mthread_mutex_lock
#define mutex_trylock	mthread_mutex_trylock
#define mutex_unlock	mthread_mutex_unlock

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
void thread_acquire(void);
int cond_wait_pool(cond_t *c, mutex_t *m, message *msg, int *status);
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
  struct dmap *w_dmap;
  struct worker_thread *w_next;
  int w_at_call;		/* the call came in a VFS_AT request */
  struct vnode *w_at_dir[2];	/* start directories of a VFS_AT call */
  int w_at_flags;		/* AT_ flags of a VFS_AT call */
};

#endif
