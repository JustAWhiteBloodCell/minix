/*
 * The threads of the NetBSD kernel programming interface.
 *
 * The NetBSD code runs in cooperative threads of libmthread:
 *
 * - A worker thread for each request of VFS that runs at the same time.
 *   A request that waits (for example a write to a full audio buffer)
 *   blocks only its worker.
 * - The interrupt thread runs the interrupt handlers of the devices.
 * - The soft interrupt thread runs the soft interrupts, the callouts and
 *   the deferred work of select (see file.c).
 * - The kernel threads of the drivers (kthread_create).
 *
 * The main loop receives the messages. It runs only when all threads
 * wait, thus it changes the state of the threads without locks. It does
 * not take the locks of the NetBSD code.
 */
#include <nbkpi.h>

#include "nbkpi_int.h"
#include "nbkpi_timer.h"

int hz;

/* The threads, by the thread ID of libmthread; lwp0 is the main thread. */
static lwp_t lwp0;
static lwp_t **lwps;
static int nlwps;
static int nextlid = 1;

#define STACK_SIZE	(64 * 1024)

static lwp_t *
lwp_alloc(void (*func)(void *), void *arg)
{
	lwp_t *l;

	l = kmem_zalloc(sizeof(*l), KM_SLEEP);
	l->l_proc = &l->l_proc0;
	l->l_proc0.p_pid = 0;
	l->l_lid = nextlid++;
	l->l_func = func;
	l->l_arg = arg;
	return l;
}

static void *
lwp_start(void *arg)
{
	lwp_t *l = arg;

	l->l_func(l->l_arg);
	return NULL;
}

/* Start a thread for l. */
static int
lwp_create(lwp_t *l)
{
	mthread_attr_t attr;
	lwp_t **nl;
	int r;

	if ((r = mthread_attr_init(&attr)) != 0 ||
	    (r = mthread_attr_setstacksize(&attr, STACK_SIZE)) != 0)
		panic("nbkpi: mthread_attr: %d", r);
	r = mthread_create(&l->l_thread, &attr, lwp_start, l);
	mthread_attr_destroy(&attr);
	if (r != 0)
		return ENOMEM;
	if (l->l_thread >= nlwps) {
		nl = realloc(lwps, (l->l_thread + 1) * sizeof(*nl));
		if (nl == NULL)
			panic("nbkpi: no memory for the threads");
		memset(nl + nlwps, 0, (l->l_thread + 1 - nlwps) * sizeof(*nl));
		lwps = nl;
		nlwps = l->l_thread + 1;
	}
	lwps[l->l_thread] = l;
	return 0;
}

lwp_t *
nbkpi_curlwp(void)
{
	mthread_thread_t t = mthread_self();

	if (t >= 0 && t < nlwps && lwps[t] != NULL)
		return lwps[t];
	return &lwp0;
}

/* ------------------------------------------------------------------ */
/* Locks                                                              */

void
mutex_init(kmutex_t *m, kmutex_type_t type, int ipl)
{
	(void)type;
	if (mthread_mutex_init(&m->mtx_mutex, NULL) != 0)
		panic("mutex_init: mthread_mutex_init failed");
	m->mtx_owner = NULL;
	m->mtx_ipl = ipl;
}

void
mutex_destroy(kmutex_t *m)
{
	KASSERT(m->mtx_owner == NULL);
	mthread_mutex_destroy(&m->mtx_mutex);
}

void
mutex_enter(kmutex_t *m)
{
	if (m->mtx_owner == curlwp)
		panic("mutex_enter: lock %p is held by this thread", m);
	if (mthread_mutex_lock(&m->mtx_mutex) != 0)
		panic("mutex_enter: mthread_mutex_lock failed");
	m->mtx_owner = curlwp;
}

int
mutex_tryenter(kmutex_t *m)
{
	if (mthread_mutex_trylock(&m->mtx_mutex) != 0)
		return 0;
	m->mtx_owner = curlwp;
	return 1;
}

void
mutex_exit(kmutex_t *m)
{
	if (m->mtx_owner != curlwp)
		panic("mutex_exit: lock %p is not held by this thread", m);
	m->mtx_owner = NULL;
	if (mthread_mutex_unlock(&m->mtx_mutex) != 0)
		panic("mutex_exit: mthread_mutex_unlock failed");
}

int
mutex_owned(const kmutex_t *m)
{
	return m->mtx_owner == curlwp;
}

kmutex_t *
mutex_obj_alloc(kmutex_type_t type, int ipl)
{
	kmutex_t *m = kmem_alloc(sizeof(*m), KM_SLEEP);

	mutex_init(m, type, ipl);
	return m;
}

void
mutex_obj_free(kmutex_t *m)
{
	mutex_destroy(m);
	kmem_free(m, sizeof(*m));
}

/* ------------------------------------------------------------------ */
/* Timers                                                             */

/*
 * The timers of the process (callouts and timed waits), in the order of
 * their expiry. One timer of libsys expires at the first of them.
 */
struct nbkpi_timer {
	clock_t		t_time;
	void		(*t_func)(void *);	/* runs in the main loop */
	void		*t_arg;
	bool		t_set;
	struct nbkpi_timer *t_next;
};
static struct nbkpi_timer *timers;

static void
timers_arm(void)
{
	if (timers == NULL)
		nbkpi_alarm_cancel();
	else
		nbkpi_alarm(timers->t_time);
}

static void
timer_stop(struct nbkpi_timer *t)
{
	struct nbkpi_timer **tp;

	if (!t->t_set)
		return;
	for (tp = &timers; *tp != NULL; tp = &(*tp)->t_next) {
		if (*tp == t) {
			*tp = t->t_next;
			break;
		}
	}
	t->t_set = false;
	timers_arm();
}

static void
timer_start(struct nbkpi_timer *t, int ticks, void (*func)(void *),
    void *arg)
{
	struct nbkpi_timer **tp;

	timer_stop(t);
	t->t_time = getticks() + (ticks > 0 ? ticks : 1);
	t->t_func = func;
	t->t_arg = arg;
	for (tp = &timers; *tp != NULL; tp = &(*tp)->t_next)
		if (!nbkpi_time_before_eq((*tp)->t_time, t->t_time))
			break;
	t->t_next = *tp;
	*tp = t;
	t->t_set = true;
	timers_arm();
}

void
nbkpi_timers_expire(void)
{
	struct nbkpi_timer *t;
	clock_t now = getticks();

	while ((t = timers) != NULL && nbkpi_time_before_eq(t->t_time, now)) {
		timers = t->t_next;
		t->t_set = false;
		t->t_func(t->t_arg);
	}
	timers_arm();
}

/* ------------------------------------------------------------------ */
/* Condition variables                                                */

void
cv_init(kcondvar_t *cv, const char *wmesg)
{
	if (mthread_cond_init(&cv->cv_cond, NULL) != 0)
		panic("cv_init: mthread_cond_init failed");
	cv->cv_wmesg = wmesg;
}

void
cv_destroy(kcondvar_t *cv)
{
	mthread_cond_destroy(&cv->cv_cond);
}

/* A timed wait: the timer wakes the threads of the condition variable. */
struct timedwait {
	struct nbkpi_timer tw_timer;
	kcondvar_t	*tw_cv;
	bool		tw_expired;
};

static void
timedwait_expire(void *arg)
{
	struct timedwait *tw = arg;

	tw->tw_expired = true;
	mthread_cond_broadcast(&tw->tw_cv->cv_cond);
}

/*
 * Wait on cv. A wait can end without a cv_signal(), as the NetBSD
 * functions permit. With ticks > 0, the wait ends after ticks clock
 * ticks with EWOULDBLOCK. With sig, the wait ends with EINTR when VFS
 * cancels the request of the thread.
 */
static int
cv_wait_common(kcondvar_t *cv, kmutex_t *m, int ticks, bool sig)
{
	lwp_t *l = curlwp;
	struct timedwait tw;
	int error = 0;

	KASSERT(m->mtx_owner == l);
	if (sig && l->l_cancelled)
		return EINTR;
	memset(&tw, 0, sizeof(tw));
	tw.tw_cv = cv;
	if (ticks > 0)
		timer_start(&tw.tw_timer, ticks, timedwait_expire, &tw);
	l->l_waitcv = cv;
	m->mtx_owner = NULL;
	if (mthread_cond_wait(&cv->cv_cond, &m->mtx_mutex) != 0)
		panic("cv_wait: mthread_cond_wait failed");
	m->mtx_owner = l;
	l->l_waitcv = NULL;
	timer_stop(&tw.tw_timer);
	if (sig && l->l_cancelled)
		error = EINTR;
	else if (tw.tw_expired)
		error = EWOULDBLOCK;
	return error;
}

void
cv_wait(kcondvar_t *cv, kmutex_t *m)
{
	(void)cv_wait_common(cv, m, 0, false);
}

int
cv_wait_sig(kcondvar_t *cv, kmutex_t *m)
{
	return cv_wait_common(cv, m, 0, true);
}

int
cv_timedwait(kcondvar_t *cv, kmutex_t *m, int ticks)
{
	return cv_wait_common(cv, m, ticks, false);
}

int
cv_timedwait_sig(kcondvar_t *cv, kmutex_t *m, int ticks)
{
	return cv_wait_common(cv, m, ticks, true);
}

void
cv_signal(kcondvar_t *cv)
{
	mthread_cond_signal(&cv->cv_cond);
}

void
cv_broadcast(kcondvar_t *cv)
{
	mthread_cond_broadcast(&cv->cv_cond);
}

/* ------------------------------------------------------------------ */
/* Kernel threads                                                     */

int
kthread_create(int pri, int flags, void *ci, void (*func)(void *),
    void *arg, lwp_t **lp, const char *fmt, ...)
{
	lwp_t *l;
	int error;

	(void)pri; (void)flags; (void)ci; (void)fmt;
	l = lwp_alloc(func, arg);
	if ((error = lwp_create(l)) != 0) {
		kmem_free(l, sizeof(*l));
		return error;
	}
	if (lp != NULL)
		*lp = l;
	return 0;
}

void
kthread_exit(int ecode)
{
	(void)ecode;
	mthread_exit(NULL);
	panic("kthread_exit: mthread_exit returned");
}

int
kthread_join(lwp_t *l)
{
	if (mthread_join(l->l_thread, NULL) != 0)
		return ESRCH;
	lwps[l->l_thread] = NULL;
	kmem_free(l, sizeof(*l));
	return 0;
}

/* ------------------------------------------------------------------ */
/* The soft interrupt thread: soft interrupts, callouts, deferred work */

struct softint {
	void		(*si_func)(void *);
	void		*si_arg;
	bool		si_pending;
	struct softint	*si_next;
};
static struct softint *softints;
static callout_t *callouts_due;		/* expired callouts, to run */
static mthread_event_t soft_event;
static bool soft_pending;
static lwp_t *soft_lwp, *intr_lwp;

static void (*deferred_func)(void);	/* the work of file.c */

static void
soft_wakeup(void)
{
	soft_pending = true;
	mthread_event_fire(&soft_event);
}

void *
softint_establish(u_int flags, void (*func)(void *), void *arg)
{
	struct softint *si;

	(void)flags;
	si = kmem_zalloc(sizeof(*si), KM_SLEEP);
	si->si_func = func;
	si->si_arg = arg;
	si->si_next = softints;
	softints = si;
	return si;
}

void
softint_disestablish(void *cookie)
{
	struct softint **sp;

	for (sp = &softints; *sp != NULL; sp = &(*sp)->si_next) {
		if (*sp == cookie) {
			*sp = ((struct softint *)cookie)->si_next;
			kmem_free(cookie, sizeof(struct softint));
			return;
		}
	}
}

void
softint_schedule(void *cookie)
{
	struct softint *si = cookie;

	si->si_pending = true;
	soft_wakeup();
}

/* The timer of a callout expires in the main loop. */
static void
callout_expire(void *arg)
{
	callout_t *c = arg;
	callout_t **cp;

	for (cp = &callouts_due; *cp != NULL; cp = &(*cp)->c_next)
		;
	c->c_next = NULL;
	*cp = c;
	soft_wakeup();
}

void
callout_init(callout_t *c, u_int flags)
{
	(void)flags;
	memset(c, 0, sizeof(*c));
	c->c_timer = kmem_zalloc(sizeof(*c->c_timer), KM_SLEEP);
}

void
callout_destroy(callout_t *c)
{
	(void)callout_stop(c);
	kmem_free(c->c_timer, sizeof(*c->c_timer));
}

void
callout_setfunc(callout_t *c, void (*func)(void *), void *arg)
{
	c->c_func = func;
	c->c_arg = arg;
}

void
callout_schedule(callout_t *c, int ticks)
{
	(void)callout_stop(c);
	c->c_pending = true;
	timer_start(c->c_timer, ticks, callout_expire, c);
}

void
callout_reset(callout_t *c, int ticks, void (*func)(void *), void *arg)
{
	callout_setfunc(c, func, arg);
	callout_schedule(c, ticks);
}

/* Stop the callout. Return true if it expired and its function runs. */
bool
callout_stop(callout_t *c)
{
	callout_t **cp;

	timer_stop(c->c_timer);
	for (cp = &callouts_due; *cp != NULL; cp = &(*cp)->c_next) {
		if (*cp == c) {
			*cp = c->c_next;
			break;
		}
	}
	c->c_pending = false;
	return c->c_running;
}

/* Stop the callout, and wait until its function returns. */
bool
callout_halt(callout_t *c, kmutex_t *m)
{
	bool running = callout_stop(c);

	while (c->c_running) {
		if (m != NULL)
			mutex_exit(m);
		mthread_yield();
		if (m != NULL)
			mutex_enter(m);
	}
	return running;
}

bool
callout_pending(callout_t *c)
{
	return c->c_pending;
}

static void __dead
soft_thread(void *arg)
{
	struct softint *si;
	callout_t *c;
	bool again;

	(void)arg;
	for (;;) {
		while (!soft_pending)
			mthread_event_wait(&soft_event);
		soft_pending = false;
		do {
			again = false;
			for (si = softints; si != NULL; si = si->si_next) {
				if (si->si_pending) {
					si->si_pending = false;
					si->si_func(si->si_arg);
					again = true;
				}
			}
			while ((c = callouts_due) != NULL) {
				callouts_due = c->c_next;
				c->c_pending = false;
				c->c_running = true;
				c->c_func(c->c_arg);
				c->c_running = false;
				again = true;
			}
			if (deferred_func != NULL)
				deferred_func();
		} while (again);
	}
}

/* Run func in the soft interrupt thread after the next wakeup. */
void
nbkpi_defer(void (*func)(void))
{
	deferred_func = func;
	soft_wakeup();
}

bool
cpu_softintr_p(void)
{
	return curlwp == soft_lwp;
}

/* ------------------------------------------------------------------ */
/* The interrupt thread                                               */

static mthread_event_t intr_event;
static bool intr_pending;

static void __dead
intr_thread(void *arg)
{
	(void)arg;
	for (;;) {
		while (!intr_pending)
			mthread_event_wait(&intr_event);
		intr_pending = false;
		nbkpi_pci_intr();
	}
}

bool
cpu_intr_p(void)
{
	return curlwp == intr_lwp;
}

/* ------------------------------------------------------------------ */
/* The main loop                                                      */

/* A worker thread runs one request of VFS at a time. */
struct worker {
	lwp_t		*w_lwp;
	mthread_event_t	w_event;
	bool		w_busy;
	message		w_msg;
	int		w_ipc_status;
	struct worker	*w_next;
};
static struct worker *workers;
static const struct chardriver *worker_tab;

static void __dead
worker_thread(void *arg)
{
	struct worker *w = arg;

	for (;;) {
		while (!w->w_busy)
			mthread_event_wait(&w->w_event);
		chardriver_process(worker_tab, &w->w_msg, w->w_ipc_status);
		w->w_lwp->l_cancelled = false;
		w->w_busy = false;
	}
}

static void
worker_dispatch(const message *m, int ipc_status)
{
	struct worker *w;

	for (w = workers; w != NULL; w = w->w_next)
		if (!w->w_busy)
			break;
	if (w == NULL) {
		w = kmem_zalloc(sizeof(*w), KM_SLEEP);
		if (mthread_event_init(&w->w_event) != 0)
			panic("nbkpi: mthread_event_init failed");
		w->w_lwp = lwp_alloc(worker_thread, w);
		if (lwp_create(w->w_lwp) != 0)
			panic("nbkpi: cannot create a worker thread");
		w->w_next = workers;
		workers = w;
	}
	w->w_msg = *m;
	w->w_ipc_status = ipc_status;
	w->w_busy = true;
	mthread_event_fire(&w->w_event);
}

/*
 * Find the thread of a request of VFS, for a cancel request. Return NULL
 * if the request is not in work.
 */
lwp_t *
nbkpi_request_lwp(endpoint_t endpt, cdev_id_t id)
{
	struct worker *w;

	for (w = workers; w != NULL; w = w->w_next)
		if (w->w_busy && w->w_lwp->l_endpt == endpt &&
		    w->w_lwp->l_id == id)
			return w->w_lwp;
	return NULL;
}

static void
threads_init(void)
{
	static bool done;

	if (done)
		return;
	done = true;
	hz = sys_hz();
	lwp0.l_proc = &lwp0.l_proc0;
	if (mthread_event_init(&soft_event) != 0 ||
	    mthread_event_init(&intr_event) != 0)
		panic("nbkpi: mthread_event_init failed");
	soft_lwp = lwp_alloc(soft_thread, NULL);
	intr_lwp = lwp_alloc(intr_thread, NULL);
	if (lwp_create(soft_lwp) != 0 || lwp_create(intr_lwp) != 0)
		panic("nbkpi: cannot create the threads");
}

/* Handle a notification. Return false if m is not one. */
static bool
handle_notify(const message *m, int ipc_status)
{
	if (!is_ipc_notify(ipc_status))
		return false;
	switch (_ENDPOINT_P(m->m_source)) {
	case HARDWARE:
		intr_pending = true;
		mthread_event_fire(&intr_event);
		break;
	case CLOCK:
		nbkpi_clock(m->m_notify.timestamp);
		break;
	}
	return true;
}

static void
receive(message *m, int *ipc_status)
{
	int r;

	if ((r = sef_receive_status(ANY, m, ipc_status)) != OK)
		panic("nbkpi: sef_receive_status failed: %d", r);
}

/* The NetBSD code of nbkpi_run(). */
struct run {
	int		(*r_func)(void *);
	void		*r_arg;
	int		r_result;
	bool		r_done;
};

static void
run_thread(void *arg)
{
	struct run *r = arg;

	r->r_result = r->r_func(r->r_arg);
	r->r_done = true;
}

/*
 * Run func(arg) in a thread, and return its result. The main loop handles
 * the interrupts and the timers until func returns: the initialization of
 * a device can wait for them. The process must not get requests of VFS
 * before this, thus nbkpi_run() is for the initialization of the process.
 */
int
nbkpi_run(int (*func)(void *), void *arg)
{
	struct run r = { func, arg, 0, false };
	lwp_t *l;
	message m;
	int ipc_status;

	threads_init();
	l = lwp_alloc(run_thread, &r);
	if (lwp_create(l) != 0)
		panic("nbkpi_run: cannot create a thread");
	for (;;) {
		mthread_yield_all();
		if (r.r_done)
			break;
		receive(&m, &ipc_status);
		if (!handle_notify(&m, ipc_status))
			printf("nbkpi_run: message %d from %d is lost\n",
			    m.m_type, m.m_source);
	}
	if (mthread_join(l->l_thread, NULL) != 0)
		panic("nbkpi_run: mthread_join failed");
	lwps[l->l_thread] = NULL;
	kmem_free(l, sizeof(*l));
	return r.r_result;
}

/* Receive and handle the messages for the character driver tab. */
void
nbkpi_main(const struct chardriver *tab)
{
	message m;
	int ipc_status;

	threads_init();
	worker_tab = tab;
	for (;;) {
		mthread_yield_all();
		receive(&m, &ipc_status);
		if (!handle_notify(&m, ipc_status))
			worker_dispatch(&m, ipc_status);
	}
}
