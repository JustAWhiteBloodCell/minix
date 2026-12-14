#define _SYSTEM	1
#define _MINIX_SYSTEM	1

#include <sys/cdefs.h>
#include <lib.h>
#include "namespace.h"

#include <minix/rs.h>

#include <sys/types.h>
#include <sys/ksem.h>

#include <errno.h>
#include <string.h>
#include <time.h>

/*
 * The _ksem_* calls: POSIX semaphores in the IPC server. sem_init(3),
 * sem_open(3) and the other semaphore functions of libpthread call these
 * functions.
 */

static endpoint_t ipc_endpt = NONE;

/*
 * Send a request to the IPC server. Look up the endpoint of the server
 * once; look it up again if the server has restarted.
 */
static int
ksem_call(int type, message *m)
{
	message copy;
	int r;

	copy = *m;
	for (;;) {
		if (ipc_endpt == NONE &&
		    minix_rs_lookup("ipc", &ipc_endpt) != OK) {
			ipc_endpt = NONE;
			errno = ENOSYS;
			return -1;
		}
		r = _syscall(ipc_endpt, type, m);
		if (r >= 0 || (errno != EDEADSRCDST && errno != ENOSYS) ||
		    copy.m_type == -1)
			return r;
		/* The server has a new endpoint: try once again. */
		ipc_endpt = NONE;
		*m = copy;
		copy.m_type = -1;
	}
}

static int
name_call(int type, message *m, const char *name)
{

	m->m_lc_ipc_ksem.name = (vir_bytes)name;
	m->m_lc_ipc_ksem.namelen = strlen(name) + 1;
	return ksem_call(type, m);
}

int
_ksem_init(unsigned int value, intptr_t *idp)
{
	message m;

	memset(&m, 0, sizeof(m));
	m.m_lc_ipc_ksem.value = value;
	if (ksem_call(IPC_KSEM_INIT, &m) < 0)
		return -1;
	*idp = m.m_lc_ipc_ksem.id;
	return 0;
}

int
_ksem_open(const char *name, int oflag, mode_t mode, unsigned int value,
	intptr_t *idp)
{
	message m;

	memset(&m, 0, sizeof(m));
	m.m_lc_ipc_ksem.oflag = oflag;
	m.m_lc_ipc_ksem.mode = mode;
	m.m_lc_ipc_ksem.value = value;
	if (name_call(IPC_KSEM_OPEN, &m, name) < 0)
		return -1;
	*idp = m.m_lc_ipc_ksem.id;
	return 0;
}

static int
id_call(int type, intptr_t id)
{
	message m;

	memset(&m, 0, sizeof(m));
	m.m_lc_ipc_ksem.id = id;
	return ksem_call(type, &m) < 0 ? -1 : 0;
}

int
_ksem_close(intptr_t id)
{

	return id_call(IPC_KSEM_CLOSE, id);
}

int
_ksem_destroy(intptr_t id)
{

	return id_call(IPC_KSEM_DESTROY, id);
}

int
_ksem_post(intptr_t id)
{

	return id_call(IPC_KSEM_POST, id);
}

int
_ksem_unlink(const char *name)
{
	message m;

	memset(&m, 0, sizeof(m));
	return name_call(IPC_KSEM_UNLINK, &m, name) < 0 ? -1 : 0;
}

static int
wait_call(intptr_t id, int flags, const struct timespec *abstime)
{
	message m;

	memset(&m, 0, sizeof(m));
	m.m_lc_ipc_ksem.id = id;
	m.m_lc_ipc_ksem.flags = flags;
	if (abstime != NULL) {
		m.m_lc_ipc_ksem.sec = abstime->tv_sec;
		m.m_lc_ipc_ksem.nsec = abstime->tv_nsec;
	}
	return ksem_call(IPC_KSEM_WAIT, &m) < 0 ? -1 : 0;
}

int
_ksem_wait(intptr_t id)
{

	return wait_call(id, 0, NULL);
}

int
_ksem_trywait(intptr_t id)
{

	return wait_call(id, IPC_KSEM_TRY, NULL);
}

int
_ksem_timedwait(intptr_t id, const struct timespec * __restrict abstime)
{

	return wait_call(id, IPC_KSEM_TIMEOUT, abstime);
}

int
_ksem_getvalue(intptr_t id, int *valuep)
{
	message m;

	memset(&m, 0, sizeof(m));
	m.m_lc_ipc_ksem.id = id;
	if (ksem_call(IPC_KSEM_GETVALUE, &m) < 0)
		return -1;
	*valuep = (int)m.m_lc_ipc_ksem.value;
	return 0;
}
