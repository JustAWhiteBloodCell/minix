#define _SYSTEM	1
#define _MINIX_SYSTEM	1

#include <sys/cdefs.h>
#include <lib.h>
#include "namespace.h"

#include <minix/rs.h>

#include <sys/types.h>
#include <sys/ipc.h>
#include <sys/msg.h>

#include <errno.h>
#include <string.h>

/*
 * System V message queues. The IPC server keeps the queues. msgsnd(2) and
 * msgrcv(2) are cancellation points: libpthread supplies msgsnd and msgrcv,
 * which call _sys_msgsnd and _sys_msgrcv.
 */

int __msgctl50(int, int, struct msqid_ds *);
ssize_t _sys_msgrcv(int, void *, size_t, long, int);
int _sys_msgsnd(int, const void *, size_t, int);

#ifdef __weak_alias
__weak_alias(msgrcv, _sys_msgrcv)
__weak_alias(_msgrcv, _sys_msgrcv)
__weak_alias(msgsnd, _sys_msgsnd)
__weak_alias(_msgsnd, _sys_msgsnd)
#endif

static int
msg_call(int type, message *m)
{
	endpoint_t ipc_pt;

	if (minix_rs_lookup("ipc", &ipc_pt) != OK) {
		errno = ENOSYS;
		return -1;
	}
	return _syscall(ipc_pt, type, m);
}

int
msgget(key_t key, int flag)
{
	message m;

	memset(&m, 0, sizeof(m));
	m.m_lc_ipc_msg.key = key;
	m.m_lc_ipc_msg.flag = flag;
	if (msg_call(IPC_MSGGET, &m) < 0)
		return -1;
	return m.m_lc_ipc_msg.id;
}

int
__msgctl50(int id, int cmd, struct msqid_ds *buf)
{
	message m;

	memset(&m, 0, sizeof(m));
	m.m_lc_ipc_msg.id = id;
	m.m_lc_ipc_msg.cmd = cmd;
	m.m_lc_ipc_msg.buf = (vir_bytes)buf;
	return msg_call(IPC_MSGCTL, &m) < 0 ? -1 : 0;
}

int
_sys_msgsnd(int id, const void *msgp, size_t size, int flag)
{
	message m;

	memset(&m, 0, sizeof(m));
	m.m_lc_ipc_msg.id = id;
	m.m_lc_ipc_msg.buf = (vir_bytes)msgp;
	m.m_lc_ipc_msg.size = size;
	m.m_lc_ipc_msg.flag = flag;
	return msg_call(IPC_MSGSND, &m) < 0 ? -1 : 0;
}

ssize_t
_sys_msgrcv(int id, void *msgp, size_t size, long type, int flag)
{
	message m;

	memset(&m, 0, sizeof(m));
	m.m_lc_ipc_msg.id = id;
	m.m_lc_ipc_msg.buf = (vir_bytes)msgp;
	m.m_lc_ipc_msg.size = size;
	m.m_lc_ipc_msg.type = type;
	m.m_lc_ipc_msg.flag = flag;
	if (msg_call(IPC_MSGRCV, &m) < 0)
		return -1;
	return m.m_lc_ipc_msg.ret;
}
