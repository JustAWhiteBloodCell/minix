/*
 * POSIX semaphores: the _ksem_* calls of libc, which sem_init(3),
 * sem_open(3) and the other semaphore functions of libpthread use.
 *
 * Each semaphore has an ID. An unnamed semaphore (sem_init) belongs to the
 * process that made it. A named semaphore (sem_open) has a name and a
 * reference for each process that opened it. When a process ends, its
 * references go, and its unnamed semaphores go too. A semaphore with
 * waiting threads stays until the last waiter goes.
 *
 * A thread that waits is blocked here: it gets its reply when another
 * thread posts, when its time-out comes, or EINTR when a signal comes.
 */

#include "inc.h"

#include <sys/ksem.h>
#include <fcntl.h>
#include <stddef.h>
#include <limits.h>

#define KSEM_MAX	8192		/* most semaphores at a time */
#define KSEM_NAME_MAX	64		/* most bytes in a name, with the null */
#define KSEM_OPEN_MAX	8192		/* most (process, semaphore) opens */
#define KSEM_VALUE_MAX	INT_MAX		/* SEM_VALUE_MAX */

struct ksem {
	int ks_in_use;
	unsigned int ks_gen;		/* changes when the slot is used again */
	unsigned int ks_value;
	char ks_name[KSEM_NAME_MAX];	/* empty: unnamed, or unlinked */
	int ks_named;			/* made by sem_open(3) */
	unsigned int ks_refs;		/* named: number of opens */
	pid_t ks_owner;			/* unnamed: process that made it */
	uid_t ks_uid;
	gid_t ks_gid;
	mode_t ks_mode;
	unsigned int ks_waiters;
};

/* A thread that waits for a semaphore. The index is the endpoint slot. */
struct kwait {
	int kw_sem;			/* index of the semaphore, or -1 */
	endpoint_t kw_endpt;
	minix_timer_t kw_timer;
	unsigned int kw_seq;		/* order of arrival */
};

/* A process that has a named semaphore open. */
struct kopen {
	pid_t ko_pid;			/* 0: entry not in use */
	int ko_sem;
};

static struct ksem ksem[KSEM_MAX];
static struct kwait kwait[NR_PROCS];
static struct kopen kopen[KSEM_OPEN_MAX];
static unsigned int kwait_seq;
static int kwait_init_done;

/*
 * Make the ID of semaphore 'index'. The generation in the ID makes an old
 * ID invalid when the slot is used again.
 */
static intptr_t
ksem_id(int index)
{

	return (intptr_t)(((ksem[index].ks_gen & 0x7fffff) << 8) |
	    (unsigned int)(index + 1));
}

static struct ksem *
ksem_get(intptr_t id, int *indexp)
{
	unsigned int index;

	if (id <= 0)
		return NULL;
	index = ((unsigned int)id & 0xff) - 1;
	if (index >= KSEM_MAX || !ksem[index].ks_in_use ||
	    ksem_id(index) != id)
		return NULL;
	*indexp = (int)index;
	return &ksem[index];
}

static void
ksem_free(int index)
{
	struct ksem *ks = &ksem[index];

	ks->ks_in_use = 0;
	ks->ks_gen++;
	ks->ks_name[0] = '\0';
}

/* Release a semaphore that nothing refers to and nothing waits for. */
static void
ksem_check_free(int index)
{
	struct ksem *ks = &ksem[index];

	if (ks->ks_in_use && ks->ks_waiters == 0 &&
	    ((ks->ks_named && ks->ks_refs == 0 && ks->ks_name[0] == '\0') ||
	    (!ks->ks_named && ks->ks_owner == 0)))
		ksem_free(index);
}

static int
ksem_alloc(unsigned int value)
{
	int i;

	for (i = 0; i < KSEM_MAX; i++) {
		if (!ksem[i].ks_in_use) {
			memset(&ksem[i].ks_value, 0,
			    sizeof(ksem[i]) - offsetof(struct ksem, ks_value));
			ksem[i].ks_in_use = 1;
			ksem[i].ks_value = value;
			return i;
		}
	}
	return -1;
}

/*
 * Check that the caller may use semaphore 'ks'. A process can use a named
 * semaphore if the permissions allow it to read and write. A process can
 * use an unnamed semaphore if it has the user ID of the owner (the
 * semaphore can be in memory that processes share).
 */
static int
ksem_access(const struct ksem *ks, endpoint_t endpt)
{
	uid_t uid;
	gid_t gid;

	uid = getnuid(endpt);
	if (uid == 0)
		return OK;
	if (!ks->ks_named)
		return uid == ks->ks_uid ? OK : EACCES;
	gid = getngid(endpt);
	if (uid == ks->ks_uid)
		return (ks->ks_mode & (S_IRUSR | S_IWUSR)) ==
		    (S_IRUSR | S_IWUSR) ? OK : EACCES;
	if (gid == ks->ks_gid)
		return (ks->ks_mode & (S_IRGRP | S_IWGRP)) ==
		    (S_IRGRP | S_IWGRP) ? OK : EACCES;
	return (ks->ks_mode & (S_IROTH | S_IWOTH)) ==
	    (S_IROTH | S_IWOTH) ? OK : EACCES;
}

static int
ksem_copy_name(const message *m, char name[KSEM_NAME_MAX])
{
	size_t len;
	int r;

	len = m->m_lc_ipc_ksem.namelen;
	if (len < 2)
		return EINVAL;
	if (len > KSEM_NAME_MAX)
		return ENAMETOOLONG;
	if ((r = sys_datacopy(m->m_source, m->m_lc_ipc_ksem.name, SELF,
	    (vir_bytes)name, len)) != OK)
		return r;
	if (name[len - 1] != '\0' || strlen(name) != len - 1)
		return EINVAL;
	/* A name starts with a slash, as in POSIX. */
	if (name[0] != '/')
		return EINVAL;
	return OK;
}

static int
ksem_find_name(const char *name)
{
	int i;

	for (i = 0; i < KSEM_MAX; i++)
		if (ksem[i].ks_in_use && ksem[i].ks_named &&
		    strcmp(ksem[i].ks_name, name) == 0)
			return i;
	return -1;
}

static struct kopen *
kopen_find(pid_t pid, int index)
{
	int i;

	for (i = 0; i < KSEM_OPEN_MAX; i++)
		if (kopen[i].ko_pid == pid && kopen[i].ko_sem == index)
			return &kopen[i];
	return NULL;
}

/*
 * The semaphore module wants process events while semaphores exist: it must
 * release the semaphores of a process that ends.
 */
static void
ksem_update_sub(void)
{
	int i;

	for (i = 0; i < KSEM_MAX; i++) {
		if (ksem[i].ks_in_use) {
			update_ksem_sub(TRUE);
			return;
		}
	}
	update_ksem_sub(FALSE);
}

static void
kwait_init(void)
{
	int i;

	if (kwait_init_done)
		return;
	for (i = 0; i < NR_PROCS; i++) {
		kwait[i].kw_sem = -1;
		init_timer(&kwait[i].kw_timer);
	}
	kwait_init_done = 1;
}

/* End the wait of the thread in 'kw'. Reply with 'result', or not at all
 * if 'result' is EDONTREPLY.
 */
static void
kwait_end(struct kwait *kw, int result)
{
	message m;
	int index;

	index = kw->kw_sem;
	kw->kw_sem = -1;
	if (tmr_is_set(&kw->kw_timer))
		cancel_timer(&kw->kw_timer);
	ksem[index].ks_waiters--;

	if (result != EDONTREPLY) {
		memset(&m, 0, sizeof(m));
		m.m_type = result;
		if (ipc_sendnb(kw->kw_endpt, &m) != OK)
			printf("IPC: ksem reply to %d failed\n", kw->kw_endpt);
	}
	ksem_check_free(index);
}

static void
kwait_timeout(int slot)
{

	if (kwait[slot].kw_sem >= 0)
		kwait_end(&kwait[slot], ETIMEDOUT);
}

/*
 * Change the absolute CLOCK_REALTIME time-out in 'm' to a number of clock
 * ticks from now. Return ETIMEDOUT if the time has already come.
 */
static int
ksem_ticks(const message *m, clock_t *ticksp)
{
	uint64_t uptime, realtime;
	time_t boottime;
	int64_t sec, ticks;
	long nsec;
	int hz, r;

	sec = m->m_lc_ipc_ksem.sec;
	nsec = m->m_lc_ipc_ksem.nsec;
	if (sec < 0 || nsec < 0 || nsec >= 1000000000L)
		return EINVAL;

	if ((r = getuptime64(&uptime, &realtime, &boottime)) != OK)
		panic("IPC: getuptime failed: %d", r);
	hz = sys_hz();

	/* Round up: the thread must not continue before the time-out. */
	ticks = sec * hz + ((int64_t)nsec * hz + 999999999) / 1000000000 -
	    ((int64_t)boottime * hz + (int64_t)realtime);
	if (ticks <= 0)
		return ETIMEDOUT;
	if (ticks > INT_MAX)
		ticks = INT_MAX;
	*ticksp = (clock_t)ticks;
	return OK;
}

/*===========================================================================*
 *				Calls					     *
 *===========================================================================*/

int
do_ksem_init(message *m)
{
	struct ksem *ks;
	int index;

	if (m->m_lc_ipc_ksem.value > KSEM_VALUE_MAX)
		return EINVAL;
	if ((index = ksem_alloc(m->m_lc_ipc_ksem.value)) < 0)
		return ENOSPC;
	ks = &ksem[index];
	ks->ks_owner = getnpid(m->m_source);
	ks->ks_uid = getnuid(m->m_source);
	ks->ks_gid = getngid(m->m_source);
	ks->ks_mode = S_IRUSR | S_IWUSR;
	ksem_update_sub();

	m->m_lc_ipc_ksem.id = ksem_id(index);
	return OK;
}

int
do_ksem_open(message *m)
{
	char name[KSEM_NAME_MAX];
	struct ksem *ks;
	struct kopen *ko;
	pid_t pid;
	int index, oflag, r, i, created = 0;

	if ((r = ksem_copy_name(m, name)) != OK)
		return r;
	oflag = m->m_lc_ipc_ksem.oflag;
	pid = getnpid(m->m_source);

	if ((index = ksem_find_name(name)) >= 0) {
		if ((oflag & (O_CREAT | O_EXCL)) == (O_CREAT | O_EXCL))
			return EEXIST;
		if ((r = ksem_access(&ksem[index], m->m_source)) != OK)
			return r;
	} else {
		if (!(oflag & O_CREAT))
			return ENOENT;
		if (m->m_lc_ipc_ksem.value > KSEM_VALUE_MAX)
			return EINVAL;
		if ((index = ksem_alloc(m->m_lc_ipc_ksem.value)) < 0)
			return ENOSPC;
		created = 1;
		ks = &ksem[index];
		ks->ks_named = 1;
		strlcpy(ks->ks_name, name, sizeof(ks->ks_name));
		ks->ks_uid = getnuid(m->m_source);
		ks->ks_gid = getngid(m->m_source);
		ks->ks_mode = m->m_lc_ipc_ksem.mode & ACCESSPERMS;
	}
	ks = &ksem[index];

	/* A process has one reference to a semaphore, also when it opens
	 * the semaphore again: libpthread gives it the same sem_t.
	 */
	if (kopen_find(pid, index) == NULL) {
		for (i = 0; i < KSEM_OPEN_MAX; i++)
			if (kopen[i].ko_pid == 0)
				break;
		if (i == KSEM_OPEN_MAX) {
			if (created)
				ksem_free(index);
			return ENFILE;
		}
		ko = &kopen[i];
		ko->ko_pid = pid;
		ko->ko_sem = index;
		ks->ks_refs++;
	}
	ksem_update_sub();

	m->m_lc_ipc_ksem.id = ksem_id(index);
	return OK;
}

int
do_ksem_close(message *m)
{
	struct ksem *ks;
	struct kopen *ko;
	int index;

	if ((ks = ksem_get(m->m_lc_ipc_ksem.id, &index)) == NULL ||
	    !ks->ks_named)
		return EINVAL;
	if ((ko = kopen_find(getnpid(m->m_source), index)) == NULL)
		return EINVAL;
	ko->ko_pid = 0;
	ks->ks_refs--;
	ksem_check_free(index);
	ksem_update_sub();
	return OK;
}

int
do_ksem_unlink(message *m)
{
	char name[KSEM_NAME_MAX];
	struct ksem *ks;
	uid_t uid;
	int index, r;

	if ((r = ksem_copy_name(m, name)) != OK)
		return r;
	if ((index = ksem_find_name(name)) < 0)
		return ENOENT;
	ks = &ksem[index];
	uid = getnuid(m->m_source);
	if (uid != 0 && uid != ks->ks_uid)
		return EACCES;

	/* The name goes now. The semaphore goes after the last close. */
	ks->ks_name[0] = '\0';
	ksem_check_free(index);
	ksem_update_sub();
	return OK;
}

int
do_ksem_destroy(message *m)
{
	struct ksem *ks;
	int index, r;

	if ((ks = ksem_get(m->m_lc_ipc_ksem.id, &index)) == NULL ||
	    ks->ks_named)
		return EINVAL;
	if ((r = ksem_access(ks, m->m_source)) != OK)
		return r;
	if (ks->ks_waiters > 0)
		return EBUSY;
	ksem_free(index);
	ksem_update_sub();
	return OK;
}

int
do_ksem_post(message *m)
{
	struct ksem *ks;
	struct kwait *kw, *first;
	int index, r, i;

	if ((ks = ksem_get(m->m_lc_ipc_ksem.id, &index)) == NULL)
		return EINVAL;
	if ((r = ksem_access(ks, m->m_source)) != OK)
		return r;

	if (ks->ks_waiters > 0) {
		/* Give the post to the thread that waited first. */
		first = NULL;
		for (i = 0; i < NR_PROCS; i++) {
			kw = &kwait[i];
			if (kw->kw_sem == index &&
			    (first == NULL || kw->kw_seq - first->kw_seq >
			    UINT_MAX / 2))
				first = kw;
		}
		assert(first != NULL);
		kwait_end(first, OK);
		return OK;
	}

	if (ks->ks_value >= KSEM_VALUE_MAX)
		return EOVERFLOW;
	ks->ks_value++;
	return OK;
}

int
do_ksem_wait(message *m)
{
	struct ksem *ks;
	struct kwait *kw;
	clock_t ticks = 0;
	int index, slot, r;

	if ((ks = ksem_get(m->m_lc_ipc_ksem.id, &index)) == NULL)
		return EINVAL;
	if ((r = ksem_access(ks, m->m_source)) != OK)
		return r;

	if (ks->ks_value > 0) {
		ks->ks_value--;
		return OK;
	}
	if (m->m_lc_ipc_ksem.flags & IPC_KSEM_TRY)
		return EAGAIN;
	if ((m->m_lc_ipc_ksem.flags & IPC_KSEM_TIMEOUT) &&
	    (r = ksem_ticks(m, &ticks)) != OK)
		return r;

	kwait_init();
	slot = _ENDPOINT_P(m->m_source);
	assert(slot >= 0 && slot < NR_PROCS);
	kw = &kwait[slot];
	assert(kw->kw_sem < 0);
	kw->kw_sem = index;
	kw->kw_endpt = m->m_source;
	kw->kw_seq = kwait_seq++;
	ks->ks_waiters++;
	if (m->m_lc_ipc_ksem.flags & IPC_KSEM_TIMEOUT)
		set_timer(&kw->kw_timer, ticks, kwait_timeout, slot);

	return SUSPEND;
}

int
do_ksem_getvalue(message *m)
{
	struct ksem *ks;
	int index, r;

	if ((ks = ksem_get(m->m_lc_ipc_ksem.id, &index)) == NULL)
		return EINVAL;
	if ((r = ksem_access(ks, m->m_source)) != OK)
		return r;
	m->m_lc_ipc_ksem.value = ks->ks_value;
	return OK;
}

/*
 * PM tells that slot 'endpt' got a signal, or ended. A waiting thread gets
 * EINTR for a signal. When a process ends, its opens and its unnamed
 * semaphores go.
 */
void
ksem_process_event(endpoint_t endpt, pid_t pid, int thread, int has_exited)
{
	struct kwait *kw;
	int i, slot;

	kwait_init();
	slot = _ENDPOINT_P(endpt);
	if (slot >= 0 && slot < NR_PROCS) {
		kw = &kwait[slot];
		if (kw->kw_sem >= 0 && kw->kw_endpt == endpt)
			kwait_end(kw, has_exited ? EDONTREPLY : EINTR);
	}

	if (!has_exited || thread || pid <= 0)
		return;

	for (i = 0; i < KSEM_OPEN_MAX; i++) {
		if (kopen[i].ko_pid == pid) {
			kopen[i].ko_pid = 0;
			ksem[kopen[i].ko_sem].ks_refs--;
			ksem_check_free(kopen[i].ko_sem);
		}
	}
	for (i = 0; i < KSEM_MAX; i++) {
		if (ksem[i].ks_in_use && !ksem[i].ks_named &&
		    ksem[i].ks_owner == pid) {
			ksem[i].ks_owner = 0;
			ksem_check_free(i);
		}
	}
	ksem_update_sub();
}

int
is_ksem_nil(void)
{
	int i;

	for (i = 0; i < KSEM_MAX; i++)
		if (ksem[i].ks_in_use)
			return FALSE;
	return TRUE;
}
