/*
 * System V shared memory, revoke and the login name of the FreeBSD shim
 * (docs/freebsd-compat.md, group 3).
 *
 * The shared memory calls go to the IPC server of MINIX, as in the MINIX
 * C library. The flags and the commands have the same values; struct
 * shmid_ds has a different layout (struct fbsd_shmid_ds).
 */
#include "shim.h"

#include <minix/com.h>
#include <sys/ipc.h>
#include <sys/shm.h>
#include <sys/stat.h>

/* The struct shmid_ds of FreeBSD on amd64. */
struct fbsd_shmid_ds {
	uint32_t cuid, cgid, uid, gid;	/* struct ipc_perm */
	uint16_t mode, seq;
	int64_t key;
	uint64_t segsz;
	int32_t lpid, cpid;
	int32_t nattch;
	int64_t atime, dtime, ctime;
};

/* The effective user ID of the caller. */
static uid_t
euid(void)
{
	struct shim_frame uf;

	memset(&uf, 0, sizeof(uf));
	(void) sys_geteuid(&uf);
	return (uid_t) uf.result;
}

/* The endpoint of the IPC server, or 0 before the first call. */
static endpoint_t ipc_endpt;

static int
ipc_call(int type, message *m, uint64_t *result)
{
	message rm;
	uint64_t res;
	static const char name[] = "ipc";

	if (ipc_endpt == 0) {
		memset(&rm, 0, sizeof(rm));
		rm.m_rs_req.name = name;
		rm.m_rs_req.name_len = sizeof(name);
		if (shim_call(RS_PROC_NR, RS_LOOKUP, &rm, &res) != 0)
			return FBSD_ENOSYS;
		ipc_endpt = rm.m_rs_req.endpoint;
	}
	return shim_call(ipc_endpt, type, m, result);
}

/* shmget(key_t key, size_t size, int flag) */
int
sys_shmget(struct shim_frame *f)
{
	message m;
	int r;

	memset(&m, 0, sizeof(m));
	m.m_lc_ipc_shmget.key = (key_t) f->rdi;
	m.m_lc_ipc_shmget.size = (size_t) f->rsi;
	m.m_lc_ipc_shmget.flag = (int) f->rdx;
	if ((r = ipc_call(IPC_SHMGET, &m, &f->result)) != 0)
		return r;
	f->result = (uint64_t) m.m_lc_ipc_shmget.retid;
	return 0;
}

/* shmat(int id, const void *addr, int flag) */
int
sys_shmat(struct shim_frame *f)
{
	message m;
	int r;

	memset(&m, 0, sizeof(m));
	m.m_lc_ipc_shmat.id = (int) f->rdi;
	m.m_lc_ipc_shmat.addr = (const void *) f->rsi;
	m.m_lc_ipc_shmat.flag = (int) f->rdx;
	if ((r = ipc_call(IPC_SHMAT, &m, &f->result)) != 0)
		return r;
	f->result = (uint64_t) m.m_lc_ipc_shmat.retaddr;
	return 0;
}

/* shmdt(const void *addr) */
int
sys_shmdt(struct shim_frame *f)
{
	message m;

	memset(&m, 0, sizeof(m));
	m.m_lc_ipc_shmdt.addr = (const void *) f->rdi;
	return ipc_call(IPC_SHMDT, &m, &f->result);
}

/* shmctl(int id, int cmd, struct shmid_ds *buf), for IPC_STAT, IPC_SET and
 * IPC_RMID.
 */
int
sys_shmctl(struct shim_frame *f)
{
	struct fbsd_shmid_ds *fb = (struct fbsd_shmid_ds *) f->rdx;
	struct shmid_ds ds;
	message m;
	int cmd = (int) f->rsi, r;

	if (cmd != IPC_STAT && cmd != IPC_SET && cmd != IPC_RMID)
		return FBSD_EINVAL;
	memset(&ds, 0, sizeof(ds));
	if (cmd == IPC_SET) {
		ds.shm_perm.uid = fb->uid;
		ds.shm_perm.gid = fb->gid;
		ds.shm_perm.mode = fb->mode;
	}
	memset(&m, 0, sizeof(m));
	m.m_lc_ipc_shmctl.id = (int) f->rdi;
	m.m_lc_ipc_shmctl.cmd = cmd;
	m.m_lc_ipc_shmctl.buf = cmd == IPC_RMID ? NULL : &ds;
	if ((r = ipc_call(IPC_SHMCTL, &m, &f->result)) != 0)
		return r;
	if (cmd == IPC_STAT) {
		memset(fb, 0, sizeof(*fb));
		fb->cuid = ds.shm_perm.cuid;
		fb->cgid = ds.shm_perm.cgid;
		fb->uid = ds.shm_perm.uid;
		fb->gid = ds.shm_perm.gid;
		fb->mode = (uint16_t) ds.shm_perm.mode;
		fb->seq = ds.shm_perm._seq;
		fb->key = ds.shm_perm._key;
		fb->segsz = ds.shm_segsz;
		fb->lpid = ds.shm_lpid;
		fb->cpid = ds.shm_cpid;
		fb->nattch = (int32_t) ds.shm_nattch;
		fb->atime = ds.shm_atime;
		fb->dtime = ds.shm_dtime;
		fb->ctime = ds.shm_ctime;
	}
	f->result = 0;
	return 0;
}

/* revoke(const char *path). MINIX cannot end the other opens of a device:
 * the shim checks the path as FreeBSD does (a character device of the
 * caller, or root), and does nothing more.
 */
int
sys_revoke(struct shim_frame *f)
{
	struct stat st;
	int r;

	if ((r = shim_stat((const char *) f->rdi, &st)) != 0)
		return r;
	if (!S_ISCHR(st.st_mode))
		return FBSD_EINVAL;
	if (euid() != 0 && euid() != st.st_uid)
		return FBSD_EPERM;
	f->result = 0;
	return 0;
}

/* The login name of the session. MINIX has none: the shim keeps the name
 * of setlogin in the process, and a child of fork gets it.
 */
#define FBSD_MAXLOGNAME	33
static char login_name[FBSD_MAXLOGNAME];

/* getlogin(char *name, u_int len) */
int
sys_getlogin(struct shim_frame *f)
{
	size_t len = strlen(login_name) + 1;

	if (f->rsi < len)
		return FBSD_ERANGE;
	memcpy((char *) f->rdi, login_name, len);
	f->result = 0;
	return 0;
}

/* setlogin(const char *name) */
int
sys_setlogin(struct shim_frame *f)
{
	const char *name = (const char *) f->rdi;
	size_t len = strlen(name) + 1;

	if (euid() != 0)
		return FBSD_EPERM;
	if (len > sizeof(login_name))
		return FBSD_EINVAL;
	memcpy(login_name, name, len);
	f->result = 0;
	return 0;
}
