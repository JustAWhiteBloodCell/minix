/*
 * Terminals and ioctl of FreeBSD programs (docs/freebsd-compat.md,
 * group 2).
 *
 * The ioctl requests of FreeBSD for terminals and files have the same
 * numbers and structures as those of MINIX (both come from 4.4BSD), with
 * one difference that the shim translates: CRTSCTS in c_cflag. FreeBSD
 * CRTSCTS is CCTS_OFLOW | CRTS_IFLOW; MINIX has one bit for both
 * directions.
 *
 * FreeBSD gets the name of a terminal with FIODGNAME (ttyname, ptsname)
 * and controls a pseudo terminal master with TIOCPTMASTER and TIOCGPTN.
 * The shim makes these from TIOCPTSNAME of MINIX and from a search of
 * /dev for the device number.
 */
#include "shim.h"

#include <sys/ioctl.h>
#include <sys/ioc_eventfd.h>
#include <sys/stat.h>
#include <sys/dirent.h>
#include <fcntl.h>
#include <termios.h>
#include <minix/callnr.h>
#include <minix/com.h>
#include <limits.h>

#define FBSD_FIODGNAME		0x80106678UL
#define FBSD_TIOCPTMASTER	0x2000741cUL
#define FBSD_TIOCGPTN		0x4004740fUL
#define FBSD_CCTS_OFLOW		0x00010000U
#define FBSD_CRTS_IFLOW		0x00020000U
#define FBSD_O_NOCTTY		0x8000

struct fbsd_fiodgname_arg {
	int len;
	void *buf;
};

static int
vfs_ioctl(int fd, unsigned long req, void *arg, uint64_t *result)
{
	message m;

	memset(&m, 0, sizeof(m));
	m.m_lc_vfs_ioctl.fd = fd;
	m.m_lc_vfs_ioctl.req = req;
	m.m_lc_vfs_ioctl.arg = (vir_bytes) arg;
	return shim_call(VFS_PROC_NR, VFS_IOCTL, &m, result);
}

/* The name of the slave of the pseudo terminal master 'fd', without
 * "/dev/", in 'pt'. Return 0, or an error if 'fd' is not a master.
 */
static int
pts_name(int fd, struct ptmget *pt, const char **name)
{
	uint64_t res;
	int r;

	if ((r = vfs_ioctl(fd, TIOCPTSNAME, pt, &res)) != 0)
		return r;
	pt->sn[sizeof(pt->sn) - 1] = '\0';
	*name = pt->sn;
	if (strncmp(*name, "/dev/", 5) == 0)
		*name += 5;
	return 0;
}

/* Find the character device 'rdev' in the directory 'dir' (with a slash
 * at the end). Write the path below /dev/ into 'out'.
 */
static int
dev_search(const char *dir, dev_t rdev, char *out, size_t outlen)
{
	char dbuf[2048], path[PATH_MAX];
	struct shim_frame of;
	struct dirent *d;
	struct stat st;
	message m;
	uint64_t got, res;
	size_t off, dlen = strlen(dir);
	int fd, found = 0;

	memset(&of, 0, sizeof(of));
	of.rdi = (uint64_t) dir;
	of.rsi = 0x00020000 | FBSD_O_CLOEXEC;	/* O_DIRECTORY of FreeBSD */
	if (sys_open(&of) != 0)
		return 0;
	fd = (int) of.result;
	while (!found) {
		memset(&m, 0, sizeof(m));
		m.m_lc_vfs_readwrite.fd = fd;
		m.m_lc_vfs_readwrite.buf = (vir_bytes) dbuf;
		m.m_lc_vfs_readwrite.len = sizeof(dbuf);
		if (shim_call(VFS_PROC_NR, VFS_GETDENTS, &m, &got) != 0 ||
		    got == 0)
			break;
		for (off = 0; off < got && !found; off += d->d_reclen) {
			d = (struct dirent *) (dbuf + off);
			if (d->d_reclen == 0)
				break;
			if (d->d_name[0] == '.' ||
			    dlen + d->d_namlen + 1 > sizeof(path))
				continue;
			memcpy(path, dir, dlen);
			memcpy(path + dlen, d->d_name, d->d_namlen);
			path[dlen + d->d_namlen] = '\0';
			if (shim_stat(path, &st) != 0 || !S_ISCHR(st.st_mode) ||
			    st.st_rdev != rdev)
				continue;
			if (strlen(path + 5) + 1 > outlen)
				continue;
			strcpy(out, path + 5);
			found = 1;
		}
	}
	memset(&m, 0, sizeof(m));
	m.m_lc_vfs_close.fd = fd;
	(void) shim_call(VFS_PROC_NR, VFS_CLOSE, &m, &res);
	return found;
}

/* FIODGNAME: the name of the device of 'fd' below /dev. */
static int
dev_name(int fd, struct fbsd_fiodgname_arg *a)
{
	struct ptmget pt;
	const char *name;
	char out[PATH_MAX];
	struct stat st;
	int r;

	if (pts_name(fd, &pt, &name) == 0) {
		if (a->len < 0 || (size_t) a->len < strlen(name) + 1)
			return FBSD_EINVAL;
		strcpy(a->buf, name);
		return 0;
	}
	if ((r = shim_fstat(fd, &st)) != 0)
		return r;
	if (!S_ISCHR(st.st_mode))
		return FBSD_EINVAL;
	if (!dev_search("/dev/pts/", st.st_rdev, out, sizeof(out)) &&
	    !dev_search("/dev/", st.st_rdev, out, sizeof(out)))
		return FBSD_EINVAL;
	if (a->len < 0 || (size_t) a->len < strlen(out) + 1)
		return FBSD_EINVAL;
	strcpy(a->buf, out);
	return 0;
}

/* ioctl(int fd, unsigned long request, ...) */
/* FIONBIO and FIOASYNC change a flag of the open file: set or clear 'flag'
 * with fcntl, as the MINIX libc does. The drivers do not know these
 * requests.
 */
static int
set_fl(int fd, int flag, int on, uint64_t *result)
{
	uint64_t fl;
	int r;

	if ((r = vfs_fcntl(fd, F_GETFL, 0, 0, &fl)) != 0)
		return r;
	fl = on ? (fl | (uint64_t) flag) : (fl & ~(uint64_t) flag);
	return vfs_fcntl(fd, F_SETFL, (int) (fl & ~(uint64_t) O_ACCMODE), 0,
	    result);
}

int
sys_ioctl(struct shim_frame *f)
{
	unsigned long req = (unsigned long) f->rsi;
	void *arg = (void *) f->rdx;
	int fd = (int) f->rdi;
	struct ptmget pt;
	struct termios t;
	const char *name;
	int r, n;

	switch (req) {
	case FIOCLEX:
	case FIONCLEX:
		return vfs_fcntl(fd, F_SETFD, req == FIOCLEX ? FD_CLOEXEC : 0,
		    0, &f->result);
	case FIONBIO:
	case FIOASYNC:
		return set_fl(fd, req == FIONBIO ? O_NONBLOCK : O_ASYNC,
		    *(int *) arg, &f->result);
	case FBSD_FIODGNAME:
		if ((r = dev_name(fd, arg)) != 0)
			return r;
		f->result = 0;
		return 0;
	case FBSD_TIOCPTMASTER:
		if (pts_name(fd, &pt, &name) != 0)
			return FBSD_EINVAL;
		f->result = 0;
		return 0;
	case FBSD_TIOCGPTN:
		if (pts_name(fd, &pt, &name) != 0 ||
		    strncmp(name, "pts/", 4) != 0)
			return FBSD_EINVAL;
		for (n = 0, name += 4; *name >= '0' && *name <= '9'; name++)
			n = n * 10 + (*name - '0');
		*(int *) arg = n;
		f->result = 0;
		return 0;
	case TIOCSETA:
	case TIOCSETAW:
	case TIOCSETAF:
		t = *(struct termios *) arg;
		if (t.c_cflag & (FBSD_CCTS_OFLOW | FBSD_CRTS_IFLOW))
			t.c_cflag = (t.c_cflag & ~FBSD_CRTS_IFLOW) | CRTSCTS;
		return vfs_ioctl(fd, req, &t, &f->result);
	case TIOCGETA:
		if ((r = vfs_ioctl(fd, req, arg, &f->result)) != 0)
			return r;
		if (((struct termios *) arg)->c_cflag & CRTSCTS)
			((struct termios *) arg)->c_cflag |= FBSD_CCTS_OFLOW |
			    FBSD_CRTS_IFLOW;
		return 0;
	default:
		return vfs_ioctl(fd, req, arg, &f->result);
	}
}

/* posix_openpt(int flags): open /dev/ptmx. On FreeBSD the slave exists
 * after this call, and grantpt and unlockpt only check the master with
 * TIOCPTMASTER. MINIX makes the slave in /dev/pts at TIOCGRANTPT, thus the
 * shim does it here.
 */
int
sys_posix_openpt(struct shim_frame *f)
{
	struct shim_frame of;
	uint64_t res;
	int r;

	if (f->rdi & ~(uint64_t) (FBSD_O_RDWR | FBSD_O_NOCTTY | FBSD_O_CLOEXEC))
		return FBSD_EINVAL;
	memset(&of, 0, sizeof(of));
	of.rdi = (uint64_t) "/dev/ptmx";
	of.rsi = f->rdi;
	if ((r = sys_open(&of)) != 0)
		return r;
	if ((r = vfs_ioctl((int) of.result, TIOCGRANTPT, NULL, &res)) != 0) {
		of.rdi = of.result;
		(void) sys_close(&of);
		return r;
	}
	f->result = of.result;
	return 0;
}

#define FBSD_SPECIALFD_EVENTFD	1
#define FBSD_SPECIALFD_INOTIFY	2
#define FBSD_IN_NONBLOCK	0x00000004
#define FBSD_IN_CLOEXEC		0x00100000
#define FBSD_EFD_SEMAPHORE	0x00000001
#define FBSD_EFD_NONBLOCK	0x00000004
#define FBSD_EFD_CLOEXEC	0x00100000

/* struct specialfd_eventfd of FreeBSD */
struct fbsd_specialfd_eventfd {
	uint32_t initval;
	int32_t flags;
};

/* struct specialfd_inotify of FreeBSD */
struct fbsd_specialfd_inotify {
	int flags;
};

/* inotify_init1(2): an inotify descriptor of VFS. */
static int
specialfd_inotify(struct shim_frame *f)
{
	const struct fbsd_specialfd_inotify *req = (const void *) f->rsi;
	message m;

	if (f->rdx != sizeof(*req) ||
	    (req->flags & ~(FBSD_IN_NONBLOCK | FBSD_IN_CLOEXEC)))
		return FBSD_EINVAL;
	memset(&m, 0, sizeof(m));
	m.m_lc_vfs_inotify.op = INOTIFY_INIT;
	m.m_lc_vfs_inotify.flags = ((req->flags & FBSD_IN_NONBLOCK) ?
	    O_NONBLOCK : 0) | ((req->flags & FBSD_IN_CLOEXEC) ? O_CLOEXEC : 0);
	return shim_call(VFS_PROC_NR, VFS_INOTIFY, &m, &f->result);
}

/* __specialfd(int type, const void *req, size_t len): an eventfd(2) is a
 * descriptor of /dev/eventfd. The FreeBSD values of EFD_NONBLOCK and
 * EFD_CLOEXEC are the values of O_NONBLOCK and O_CLOEXEC. An inotify
 * descriptor is a descriptor of VFS.
 */
int
sys___specialfd(struct shim_frame *f)
{
	const struct fbsd_specialfd_eventfd *req = (const void *) f->rsi;
	struct eventfd_init init;
	struct shim_frame of, cf;
	uint64_t res;
	int r;

	if (f->rdi == FBSD_SPECIALFD_INOTIFY)
		return specialfd_inotify(f);
	if (f->rdi != FBSD_SPECIALFD_EVENTFD)
		return FBSD_EINVAL;
	if (f->rdx != sizeof(*req) || (req->flags & ~(FBSD_EFD_SEMAPHORE |
	    FBSD_EFD_NONBLOCK | FBSD_EFD_CLOEXEC)))
		return FBSD_EINVAL;
	memset(&of, 0, sizeof(of));
	of.rdi = (uint64_t) EVENTFD_DEVICE;
	of.rsi = FBSD_O_RDWR | (uint32_t) (req->flags &
	    (FBSD_EFD_NONBLOCK | FBSD_EFD_CLOEXEC));
	if ((r = sys_open(&of)) != 0)
		return r;
	init.initval = req->initval;
	init.semaphore = (req->flags & FBSD_EFD_SEMAPHORE) != 0;
	if ((r = vfs_ioctl((int) of.result, EFDIOC_INIT, &init, &res)) != 0) {
		memset(&cf, 0, sizeof(cf));
		cf.rdi = of.result;
		(void) sys_close(&cf);
		return r;
	}
	f->result = of.result;
	return 0;
}
