/*
 * kqueue and kevent of FreeBSD programs (docs/freebsd-compat.md, group 2).
 *
 * VFS keeps the kqueues of MINIX-CS, with the NetBSD struct kevent. The
 * shim translates each change and each event:
 * - FreeBSD struct kevent has a short filter, a short flags field and
 *   ext[4] (64 bytes); NetBSD has 32-bit fields and no ext (40 bytes).
 * - The FreeBSD filters are -1 (EVFILT_READ) to -7 (EVFILT_TIMER); the
 *   NetBSD filters are 0 to 6 in the same order. EVFILT_USER is -11 on
 *   FreeBSD and 8 on NetBSD. EVFILT_EMPTY is -13 on FreeBSD and 9 on
 *   NetBSD.
 * - The EV_ flags and the NOTE_ flags of the vnode, process and user
 *   filters have the same values.
 * - A FreeBSD timer can give its period in seconds, milliseconds,
 *   microseconds or nanoseconds; a MINIX timer has milliseconds.
 */
#include "shim.h"

#include <sys/event.h>
#include <fcntl.h>
#include <minix/callnr.h>
#include <minix/com.h>

#define FBSD_EVFILT_TIMER	(-7)
#define FBSD_EVFILT_LAST	(-7)	/* the last filter in the same order */
#define FBSD_EVFILT_USER	(-11)
#define FBSD_EVFILT_EMPTY	(-13)
#define FBSD_NOTE_SECONDS	0x01
#define FBSD_NOTE_MSECONDS	0x02
#define FBSD_NOTE_USECONDS	0x04
#define FBSD_NOTE_NSECONDS	0x08
#define FBSD_NOTE_TIMER_UNITS	0x0f
#define FBSD_EV_SAME		0xf0ff	/* the EV_ flags of both systems */

/* The changes and events that the shim translates in one VFS call. */
#define KEV_BATCH		32

struct fbsd_kevent {
	uint64_t ident;
	int16_t filter;
	uint16_t flags;
	uint32_t fflags;
	int64_t data;
	void *udata;
	uint64_t ext[4];
};

static int
kqueue_call(int flags, uint64_t *result)
{
	message m;

	memset(&m, 0, sizeof(m));
	m.m_lc_vfs_kqueue.flags = flags;
	return shim_call(VFS_PROC_NR, VFS_KQUEUE, &m, result);
}

/* kqueue(void) */
int
sys_kqueue(struct shim_frame *f)
{
	return kqueue_call(0, &f->result);
}

/* kqueuex(u_int flags) */
int
sys_kqueuex(struct shim_frame *f)
{
	if (f->rdi & ~(uint64_t) FBSD_KQUEUE_CLOEXEC)
		return FBSD_EINVAL;
	return kqueue_call((f->rdi & FBSD_KQUEUE_CLOEXEC) ? O_CLOEXEC : 0,
	    &f->result);
}

/* A FreeBSD timer period in milliseconds, rounded up. */
static int64_t
timer_ms(int64_t data, uint32_t fflags)
{
	switch (fflags & FBSD_NOTE_TIMER_UNITS) {
	case FBSD_NOTE_SECONDS:
		return data * 1000;
	case FBSD_NOTE_USECONDS:
		return (data + 999) / 1000;
	case FBSD_NOTE_NSECONDS:
		return (data + 999999) / 1000000;
	default:
		return data;
	}
}

static int
kev_in(const struct fbsd_kevent *fk, struct kevent *k)
{
	memset(k, 0, sizeof(*k));
	if (fk->filter == FBSD_EVFILT_USER)
		k->filter = EVFILT_USER;
	else if (fk->filter == FBSD_EVFILT_EMPTY)
		k->filter = EVFILT_EMPTY;
	else if (fk->filter >= FBSD_EVFILT_LAST && fk->filter <= -1)
		k->filter = (uint32_t) (-fk->filter - 1);
	else
		return FBSD_EINVAL;
	k->ident = (uintptr_t) fk->ident;
	k->flags = fk->flags & FBSD_EV_SAME;
	k->fflags = fk->fflags;
	k->data = fk->data;
	k->udata = (intptr_t) fk->udata;
	if (fk->filter == FBSD_EVFILT_TIMER) {
		if (fk->fflags & ~(uint32_t) FBSD_NOTE_TIMER_UNITS)
			return FBSD_EINVAL;
		k->fflags = 0;
		k->data = timer_ms(fk->data, fk->fflags);
		if (fk->data > 0 && k->data == 0)
			k->data = 1;
	}
	return 0;
}

static void
kev_out(const struct kevent *k, struct fbsd_kevent *fk)
{
	memset(fk, 0, sizeof(*fk));
	fk->ident = k->ident;
	if (k->filter == EVFILT_USER)
		fk->filter = FBSD_EVFILT_USER;
	else if (k->filter == EVFILT_EMPTY)
		fk->filter = FBSD_EVFILT_EMPTY;
	else
		fk->filter = (int16_t) (-(int) k->filter - 1);
	fk->flags = (uint16_t) k->flags;
	fk->fflags = k->fflags;
	fk->data = k->data;
	fk->udata = (void *) k->udata;
}

static int
kevent_call(int kq, const struct kevent *changes, size_t nchanges,
	struct kevent *events, size_t nevents, const void *timeout,
	uint64_t *result)
{
	message m;

	memset(&m, 0, sizeof(m));
	m.m_lc_vfs_kevent.fd = kq;
	m.m_lc_vfs_kevent.changelist = (vir_bytes) changes;
	m.m_lc_vfs_kevent.nchanges = nchanges;
	m.m_lc_vfs_kevent.eventlist = (vir_bytes) events;
	m.m_lc_vfs_kevent.nevents = nevents;
	m.m_lc_vfs_kevent.timeout = (vir_bytes) timeout;
	return shim_call(VFS_PROC_NR, VFS_KEVENT, &m, result);
}

/* kevent(int kq, const struct kevent *changelist, int nchanges,
 * struct kevent *eventlist, int nevents, const struct timespec *timeout).
 * struct timespec has the same layout. The changes go to VFS in batches;
 * the last batch also collects the events. A call returns at most
 * KEV_BATCH events.
 */
int
sys_kevent(struct shim_frame *f)
{
	const struct fbsd_kevent *fchanges = (const struct fbsd_kevent *) f->rsi;
	struct fbsd_kevent *fevents = (struct fbsd_kevent *) f->r10;
	struct kevent changes[KEV_BATCH], events[KEV_BATCH];
	static const struct { int64_t s; long ns; } zero = { 0, 0 };
	int kq = (int) f->rdi;
	int nchanges = (int) f->rdx, nevents = (int) f->r8;
	int done = 0, n, i, r, last;
	uint64_t res;

	if (nchanges < 0 || nevents < 0)
		return FBSD_EINVAL;
	if (nevents > KEV_BATCH)
		nevents = KEV_BATCH;
	do {
		n = nchanges - done;
		if (n > KEV_BATCH)
			n = KEV_BATCH;
		last = (done + n == nchanges);
		for (i = 0; i < n; i++)
			if ((r = kev_in(&fchanges[done + i], &changes[i])) != 0)
				return r;
		if (last)
			r = kevent_call(kq, changes, n, events, nevents,
			    (const void *) f->r9, &res);
		else
			r = kevent_call(kq, changes, n, NULL, 0, &zero, &res);
		if (r != 0)
			return r;
		done += n;
	} while (!last);

	for (i = 0; i < (int) res; i++)
		kev_out(&events[i], &fevents[i]);
	f->result = res;
	return 0;
}

/* Make the kqueue 'kq' of a process descriptor (pdfork in sys_exec.c)
 * readable when the process 'pid' exits, as a process descriptor of
 * FreeBSD is. VFS does not know a process that has exited: then a user
 * event that is triggered makes the kqueue readable. Returns 0 or a
 * FreeBSD errno.
 */
int
shim_procdesc_watch(int kq, pid_t pid)
{
	struct kevent k;
	uint64_t res;
	int r;

	EV_SET(&k, pid, EVFILT_PROC, EV_ADD, NOTE_EXIT, 0, 0);
	if ((r = kevent_call(kq, &k, 1, NULL, 0, NULL, &res)) == FBSD_ESRCH) {
		EV_SET(&k, 0, EVFILT_USER, EV_ADD, NOTE_TRIGGER, 0, 0);
		r = kevent_call(kq, &k, 1, NULL, 0, NULL, &res);
	}
	return r;
}
