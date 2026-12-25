/*
 * Sockets of FreeBSD programs (docs/freebsd-compat.md, group 2).
 *
 * The socket calls of MINIX-CS have the BSD layout of NetBSD: struct
 * sockaddr with sa_len, struct msghdr, the SOCK_ types and flags, SOL_SOCKET
 * and most SO_ and MSG_ values are the same as on FreeBSD. The shim
 * translates the values that differ: AF_INET6, SO_SNDTIMEO, SO_RCVTIMEO,
 * SO_TIMESTAMP, MSG_NOSIGNAL and MSG_CMSG_CLOEXEC.
 */
#include "shim.h"

#include <sys/socket.h>
#include <sys/mman.h>
#include <sys/un.h>
#include <minix/callnr.h>
#include <minix/com.h>

#define FBSD_AF_INET6		28
#define FBSD_SO_TIMESTAMP	0x0400
#define FBSD_SO_SNDTIMEO	0x1005
#define FBSD_SO_RCVTIMEO	0x1006
#define FBSD_MSG_NOSIGNAL	0x20000
#define FBSD_MSG_CMSG_CLOEXEC	0x40000
/* The MSG_ flags with the same values on FreeBSD and MINIX: OOB, PEEK,
 * DONTROUTE, EOR, TRUNC, CTRUNC, WAITALL, DONTWAIT.
 */
#define FBSD_MSG_SAME		0xff

/* The largest address that the shim copies to translate its family. */
#define ADDR_MAX		128

static int
family_in(int af)
{
	return af == FBSD_AF_INET6 ? AF_INET6 : af;
}

static int
family_out(int af)
{
	return af == AF_INET6 ? FBSD_AF_INET6 : af;
}

static int
msg_flags_in(uint64_t flags, int *mflags)
{
	*mflags = (int) (flags & FBSD_MSG_SAME);
	if (flags & FBSD_MSG_NOSIGNAL)
		*mflags |= MSG_NOSIGNAL;
	if (flags & FBSD_MSG_CMSG_CLOEXEC)
		*mflags |= MSG_CMSG_CLOEXEC;
	if (flags & ~(uint64_t) (FBSD_MSG_SAME | FBSD_MSG_NOSIGNAL |
	    FBSD_MSG_CMSG_CLOEXEC))
		return FBSD_EINVAL;
	return 0;
}

static int
msg_flags_out(int mflags)
{
	return mflags & FBSD_MSG_SAME;
}

/* Copy the address 'addr' of length 'len' into 'buf' with the family of
 * MINIX. Return the address to give to VFS.
 */
static const void *
addr_in(const void *addr, uint64_t len, uint8_t *buf)
{
	if (addr == NULL || len < 2 || len > ADDR_MAX ||
	    ((const uint8_t *) addr)[1] != FBSD_AF_INET6)
		return addr;
	memcpy(buf, addr, len);
	buf[1] = AF_INET6;
	return buf;
}

/* Give the family of FreeBSD to an address that VFS wrote. */
static void
addr_out(void *addr, uint64_t len)
{
	if (addr != NULL && len >= 2)
		((uint8_t *) addr)[1] = (uint8_t) family_out(((uint8_t *) addr)[1]);
}

static int
sock_call(int call, message *m, uint64_t *result)
{
	return shim_call(VFS_PROC_NR, call, m, result);
}

/* socket(int domain, int type, int protocol) */
int
sys_socket(struct shim_frame *f)
{
	message m;

	memset(&m, 0, sizeof(m));
	m.m_lc_vfs_socket.domain = family_in((int) f->rdi);
	m.m_lc_vfs_socket.type = (int) f->rsi;
	m.m_lc_vfs_socket.protocol = (int) f->rdx;
	return sock_call(VFS_SOCKET, &m, &f->result);
}

/* socketpair(int domain, int type, int protocol, int *sv) */
int
sys_socketpair(struct shim_frame *f)
{
	int *sv = (int *) f->r10;
	message m;
	int r;

	/* FreeBSD has socket pairs only for AF_UNIX. */
	if ((int) f->rdi != AF_UNIX)
		return FBSD_EOPNOTSUPP;
	/* A bad sv gives EFAULT here, before the sockets exist. */
	sv[0] = sv[1] = -1;
	memset(&m, 0, sizeof(m));
	m.m_lc_vfs_socket.domain = family_in((int) f->rdi);
	m.m_lc_vfs_socket.type = (int) f->rsi;
	m.m_lc_vfs_socket.protocol = (int) f->rdx;
	if ((r = sock_call(VFS_SOCKETPAIR, &m, &f->result)) != 0)
		return r;
	sv[0] = m.m_vfs_lc_fdpair.fd0;
	sv[1] = m.m_vfs_lc_fdpair.fd1;
	f->result = 0;
	return 0;
}

static int
addr_call(struct shim_frame *f, int call)
{
	uint8_t buf[ADDR_MAX];
	message m;

	memset(&m, 0, sizeof(m));
	m.m_lc_vfs_sockaddr.fd = (int) f->rdi;
	m.m_lc_vfs_sockaddr.addr = (vir_bytes) addr_in((const void *) f->rsi,
	    f->rdx, buf);
	m.m_lc_vfs_sockaddr.addr_len = (socklen_t) f->rdx;
	return sock_call(call, &m, &f->result);
}

/* bind(int s, const struct sockaddr *addr, socklen_t addrlen) */
int sys_bind(struct shim_frame *f) { return addr_call(f, VFS_BIND); }
/* connect(int s, const struct sockaddr *name, socklen_t namelen) */
int sys_connect(struct shim_frame *f) { return addr_call(f, VFS_CONNECT); }

/* listen(int s, int backlog) */
int
sys_listen(struct shim_frame *f)
{
	message m;

	memset(&m, 0, sizeof(m));
	m.m_lc_vfs_listen.fd = (int) f->rdi;
	m.m_lc_vfs_listen.backlog = (int) f->rsi;
	return sock_call(VFS_LISTEN, &m, &f->result);
}

/* A call that writes an address: accept, getsockname, getpeername. */
static int
name_call(struct shim_frame *f, int call, int fd, void *addr,
	socklen_t *lenp)
{
	message m;
	int r;

	memset(&m, 0, sizeof(m));
	m.m_lc_vfs_sockaddr.fd = fd;
	m.m_lc_vfs_sockaddr.addr = (vir_bytes) addr;
	m.m_lc_vfs_sockaddr.addr_len = (addr != NULL && lenp != NULL) ? *lenp :
	    0;
	if ((r = sock_call(call, &m, &f->result)) != 0)
		return r;
	if (addr != NULL && lenp != NULL) {
		addr_out(addr, *lenp < m.m_vfs_lc_socklen.len ? *lenp :
		    m.m_vfs_lc_socklen.len);
		*lenp = m.m_vfs_lc_socklen.len;
	}
	return 0;
}

#define FBSD_SOCK_CLOEXEC	0x10000000
#define FBSD_SOCK_NONBLOCK	0x20000000

/* accept4(int s, struct sockaddr *addr, socklen_t *addrlen, int flags):
 * accept, then the flags with fcntl.
 */
int
sys_accept4(struct shim_frame *f)
{
	struct shim_frame cf;
	uint64_t flags = f->r10;
	int fd, r;

	if (flags & ~(uint64_t) (FBSD_SOCK_CLOEXEC | FBSD_SOCK_NONBLOCK))
		return FBSD_EINVAL;
	if ((r = name_call(f, VFS_ACCEPT, (int) f->rdi, (void *) f->rsi,
	    (socklen_t *) f->rdx)) != 0)
		return r;
	fd = (int) f->result;
	memset(&cf, 0, sizeof(cf));
	if (flags & FBSD_SOCK_CLOEXEC) {
		cf.rdi = (uint64_t) fd;
		cf.rsi = 2;		/* F_SETFD */
		cf.rdx = 1;		/* FD_CLOEXEC */
		(void) sys_fcntl(&cf);
	}
	if (flags & FBSD_SOCK_NONBLOCK) {
		cf.rdi = (uint64_t) fd;
		cf.rsi = 4;		/* F_SETFL */
		cf.rdx = 0x0004;	/* O_NONBLOCK of FreeBSD */
		(void) sys_fcntl(&cf);
	}
	f->result = (uint64_t) fd;
	return 0;
}

/* accept(int s, struct sockaddr *addr, socklen_t *addrlen) */
int
sys_accept(struct shim_frame *f)
{
	f->r10 = 0;
	return sys_accept4(f);
}

int
sys_getsockname(struct shim_frame *f)
{
	int r;

	if ((r = name_call(f, VFS_GETSOCKNAME, (int) f->rdi, (void *) f->rsi,
	    (socklen_t *) f->rdx)) == 0)
		f->result = 0;
	return r;
}

int
sys_getpeername(struct shim_frame *f)
{
	int r;

	if ((r = name_call(f, VFS_GETPEERNAME, (int) f->rdi, (void *) f->rsi,
	    (socklen_t *) f->rdx)) == 0)
		f->result = 0;
	return r;
}

static int
sockopt_in(int level, int name)
{
	if (level != SOL_SOCKET)
		return name;
	switch (name) {
	case FBSD_SO_SNDTIMEO:	return SO_SNDTIMEO;
	case FBSD_SO_RCVTIMEO:	return SO_RCVTIMEO;
	case FBSD_SO_TIMESTAMP:	return SO_TIMESTAMP;
	default:		return name;
	}
}

/* setsockopt(int s, int level, int optname, const void *optval,
 * socklen_t optlen). struct timeval has the same layout.
 */
int
sys_setsockopt(struct shim_frame *f)
{
	message m;

	memset(&m, 0, sizeof(m));
	m.m_lc_vfs_sockopt.fd = (int) f->rdi;
	m.m_lc_vfs_sockopt.level = (int) f->rsi;
	m.m_lc_vfs_sockopt.name = sockopt_in((int) f->rsi, (int) f->rdx);
	m.m_lc_vfs_sockopt.buf = (vir_bytes) f->r10;
	m.m_lc_vfs_sockopt.len = (socklen_t) f->r8;
	return sock_call(VFS_SETSOCKOPT, &m, &f->result);
}

#define FBSD_LOCAL_PEERCRED	1	/* level 0 of AF_UNIX */
#define FBSD_XUCRED_SIZE	88

/* The family of the socket 'fd', or -1. */
static int
sock_family(int fd)
{
	struct sockaddr_storage ss;
	message m;
	uint64_t res;

	memset(&m, 0, sizeof(m));
	memset(&ss, 0, sizeof(ss));
	m.m_lc_vfs_sockaddr.fd = fd;
	m.m_lc_vfs_sockaddr.addr = (vir_bytes) &ss;
	m.m_lc_vfs_sockaddr.addr_len = sizeof(ss);
	if (sock_call(VFS_GETSOCKNAME, &m, &res) != 0)
		return -1;
	return ss.ss_family;
}

/* LOCAL_PEERCRED: the struct xucred of the peer of a local socket, from
 * LOCAL_PEEREID of MINIX. D-Bus checks the user of a client with it.
 */
static int
peercred(struct shim_frame *f, void *buf, socklen_t *lenp)
{
	struct unpcbid id;
	uint8_t xu[FBSD_XUCRED_SIZE];
	uint32_t v;
	int16_t ngroups = 1;
	int64_t pid;
	message m;
	int r;

	memset(&m, 0, sizeof(m));
	m.m_lc_vfs_sockopt.fd = (int) f->rdi;
	m.m_lc_vfs_sockopt.level = 0;
	m.m_lc_vfs_sockopt.name = LOCAL_PEEREID;
	m.m_lc_vfs_sockopt.buf = (vir_bytes) &id;
	m.m_lc_vfs_sockopt.len = sizeof(id);
	if ((r = sock_call(VFS_GETSOCKOPT, &m, &f->result)) != 0)
		return r;
	/* cr_version (XUCRED_VERSION 0), cr_uid, cr_ngroups, cr_groups[16],
	 * cr_pid
	 */
	memset(xu, 0, sizeof(xu));
	v = id.unp_euid;
	memcpy(xu + 4, &v, 4);
	memcpy(xu + 8, &ngroups, 2);
	v = id.unp_egid;
	memcpy(xu + 12, &v, 4);
	pid = id.unp_pid;
	memcpy(xu + 80, &pid, 8);
	if (*lenp < sizeof(xu))
		return FBSD_EINVAL;
	memcpy(buf, xu, sizeof(xu));
	*lenp = sizeof(xu);
	f->result = 0;
	return 0;
}

/* getsockopt(int s, int level, int optname, void *optval,
 * socklen_t *optlen)
 */
int
sys_getsockopt(struct shim_frame *f)
{
	socklen_t *lenp = (socklen_t *) f->r8;
	message m;
	int r;

	if (f->rsi == 0 && f->rdx == FBSD_LOCAL_PEERCRED &&
	    sock_family((int) f->rdi) == AF_UNIX)
		return peercred(f, (void *) f->r10, lenp);
	memset(&m, 0, sizeof(m));
	m.m_lc_vfs_sockopt.fd = (int) f->rdi;
	m.m_lc_vfs_sockopt.level = (int) f->rsi;
	m.m_lc_vfs_sockopt.name = sockopt_in((int) f->rsi, (int) f->rdx);
	m.m_lc_vfs_sockopt.buf = (vir_bytes) f->r10;
	m.m_lc_vfs_sockopt.len = *lenp;
	if ((r = sock_call(VFS_GETSOCKOPT, &m, &f->result)) != 0)
		return r;
	*lenp = m.m_vfs_lc_socklen.len;
	f->result = 0;
	return 0;
}

/* sendto(int s, const void *buf, size_t len, int flags,
 * const struct sockaddr *to, socklen_t tolen)
 */
int
sys_sendto(struct shim_frame *f)
{
	uint8_t buf[ADDR_MAX];
	message m;
	int flags, r;

	if ((r = msg_flags_in(f->r10, &flags)) != 0)
		return r;
	memset(&m, 0, sizeof(m));
	m.m_lc_vfs_sendrecv.fd = (int) f->rdi;
	m.m_lc_vfs_sendrecv.buf = (vir_bytes) f->rsi;
	m.m_lc_vfs_sendrecv.len = (size_t) f->rdx;
	m.m_lc_vfs_sendrecv.flags = flags;
	m.m_lc_vfs_sendrecv.addr = (vir_bytes) addr_in((const void *) f->r8,
	    f->r9, buf);
	m.m_lc_vfs_sendrecv.addr_len = (socklen_t) f->r9;
	return sock_call(VFS_SENDTO, &m, &f->result);
}

/* recvfrom(int s, void *buf, size_t len, int flags,
 * struct sockaddr *from, socklen_t *fromlen)
 */
int
sys_recvfrom(struct shim_frame *f)
{
	void *addr = (void *) f->r8;
	socklen_t *lenp = (socklen_t *) f->r9;
	message m;
	int flags, r;

	if ((r = msg_flags_in(f->r10, &flags)) != 0)
		return r;
	if (addr != NULL && lenp == NULL)
		return 14;		/* EFAULT */
	memset(&m, 0, sizeof(m));
	m.m_lc_vfs_sendrecv.fd = (int) f->rdi;
	m.m_lc_vfs_sendrecv.buf = (vir_bytes) f->rsi;
	m.m_lc_vfs_sendrecv.len = (size_t) f->rdx;
	m.m_lc_vfs_sendrecv.flags = flags;
	m.m_lc_vfs_sendrecv.addr = (vir_bytes) addr;
	m.m_lc_vfs_sendrecv.addr_len = addr != NULL ? *lenp : 0;
	if ((r = sock_call(VFS_RECVFROM, &m, &f->result)) != 0)
		return r;
	if (addr != NULL) {
		addr_out(addr, *lenp < m.m_vfs_lc_socklen.len ? *lenp :
		    m.m_vfs_lc_socklen.len);
		*lenp = m.m_vfs_lc_socklen.len;
	}
	return 0;
}

/* struct msghdr: the same layout on FreeBSD and MINIX. */
struct fbsd_msghdr {
	void *msg_name;
	uint32_t msg_namelen;
	struct fbsd_iovec { void *base; size_t len; } *msg_iov;
	int msg_iovlen;
	void *msg_control;
	uint32_t msg_controllen;
	int msg_flags;
};

typedef char check_msghdr[sizeof(struct fbsd_msghdr) == sizeof(struct msghdr)
    ? 1 : -1];

/* A buffer of the shim, from mmap, for data that can be large: for
 * example the data of a msghdr with more than one part (VFS takes one
 * part). Return NULL if there is no memory.
 */
void *
shim_buf_get(size_t len)
{
	struct shim_frame mf;

	memset(&mf, 0, sizeof(mf));
	mf.rsi = len;
	mf.rdx = PROT_READ | PROT_WRITE;
	mf.r10 = 0x1000 | 0x0002;	/* MAP_ANON | MAP_PRIVATE of FreeBSD */
	mf.r8 = (uint64_t) -1;
	if (sys_mmap(&mf) != 0)
		return NULL;
	return (void *) mf.result;
}

void
shim_buf_put(void *p, size_t len)
{
	struct shim_frame mf;

	memset(&mf, 0, sizeof(mf));
	mf.rdi = (uint64_t) p;
	mf.rsi = len;
	(void) sys_munmap(&mf);
}

/* Control data. The cmsghdr and the alignment of FreeBSD are those of
 * MINIX, and SCM_RIGHTS is the same. SCM_CREDS of FreeBSD carries a struct
 * cmsgcred; SCM_CREDS of MINIX carries a struct sockcred. A sender gives an
 * SCM_CREDS chunk to send its credentials; UDS then puts them in the
 * message.
 */
#define FBSD_SCM_CREDS		0x03
#define FBSD_CMGROUP_MAX	16
#define FBSD_MSG_CTRUNC		0x20
#define CTL_MAX			1024	/* the largest control data */

struct fbsd_cmsgcred {
	int32_t cmcred_pid;
	uint32_t cmcred_uid;
	uint32_t cmcred_euid;
	uint32_t cmcred_gid;
	int16_t cmcred_ngroups;
	uint32_t cmcred_groups[FBSD_CMGROUP_MAX];
};

/* Copy the control data of a FreeBSD sendmsg into 'out' with the types of
 * MINIX. Return its length, or -1 if it is not valid or too large.
 */
static int
ctl_in(const struct fbsd_msghdr *msg, char *out)
{
	struct msghdr in, mo;
	struct cmsghdr *c, *o;
	size_t len;

	if (msg->msg_controllen > CTL_MAX)
		return -1;
	memset(&in, 0, sizeof(in));
	in.msg_control = msg->msg_control;
	in.msg_controllen = msg->msg_controllen;
	memset(&mo, 0, sizeof(mo));
	mo.msg_control = out;
	mo.msg_controllen = CTL_MAX;
	memset(out, 0, CTL_MAX);
	o = CMSG_FIRSTHDR(&mo);
	for (c = CMSG_FIRSTHDR(&in); c != NULL; c = CMSG_NXTHDR(&in, c)) {
		if (c->cmsg_len < CMSG_LEN(0) || c->cmsg_len >
		    msg->msg_controllen - (size_t) ((char *) c - (char *)
		    msg->msg_control))
			return -1;
		if (c->cmsg_level == SOL_SOCKET &&
		    c->cmsg_type == FBSD_SCM_CREDS) {
			o->cmsg_len = CMSG_LEN(0);
			o->cmsg_level = SOL_SOCKET;
			o->cmsg_type = SCM_CREDS;
		} else
			memcpy(o, c, c->cmsg_len);
		o = (struct cmsghdr *) ((char *) o +
		    CMSG_SPACE(o->cmsg_len - CMSG_LEN(0)));
	}
	len = (size_t) ((char *) o - out);
	return (int) len;
}

/* Copy the control data 'in' of length 'len' that VFS wrote into the
 * buffer of the FreeBSD msghdr 'msg' with the types of FreeBSD. Set the
 * length that it has, and MSG_CTRUNC if it does not fit.
 */
static void
ctl_out(struct fbsd_msghdr *msg, char *in, size_t len, int *flags)
{
	struct fbsd_cmsgcred cc;
	struct sockcred *sc;
	struct msghdr mi;
	struct cmsghdr *c, ch;
	const void *data;
	size_t dlen, pos = 0, space;
	int i;

	memset(&mi, 0, sizeof(mi));
	mi.msg_control = in;
	mi.msg_controllen = len;
	for (c = CMSG_FIRSTHDR(&mi); c != NULL; c = CMSG_NXTHDR(&mi, c)) {
		ch = *c;
		data = CMSG_DATA(c);
		dlen = c->cmsg_len - CMSG_LEN(0);
		if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_CREDS &&
		    dlen >= sizeof(*sc)) {
			sc = (struct sockcred *) CMSG_DATA(c);
			memset(&cc, 0, sizeof(cc));
			cc.cmcred_pid = sc->sc_pid;
			cc.cmcred_uid = sc->sc_uid;
			cc.cmcred_euid = sc->sc_euid;
			cc.cmcred_gid = sc->sc_gid;
			cc.cmcred_ngroups = 1;
			cc.cmcred_groups[0] = sc->sc_egid;
			for (i = 0; i < sc->sc_ngroups &&
			    cc.cmcred_ngroups < FBSD_CMGROUP_MAX; i++)
				cc.cmcred_groups[cc.cmcred_ngroups++] =
				    sc->sc_groups[i];
			ch.cmsg_type = FBSD_SCM_CREDS;
			data = &cc;
			dlen = sizeof(cc);
		}
		ch.cmsg_len = CMSG_LEN(dlen);
		space = CMSG_SPACE(dlen);
		if (pos + ch.cmsg_len > msg->msg_controllen) {
			*flags |= FBSD_MSG_CTRUNC;
			break;
		}
		memcpy((char *) msg->msg_control + pos, &ch, sizeof(ch));
		memcpy((char *) msg->msg_control + pos + CMSG_LEN(0), data,
		    dlen);
		pos += space;
	}
	msg->msg_controllen = pos < msg->msg_controllen ? pos :
	    msg->msg_controllen;
}

/* sendmsg(int s, const struct msghdr *msg, int flags) and
 * recvmsg(int s, struct msghdr *msg, int flags)
 */
static int
msg_call(struct shim_frame *f, int call)
{
	struct fbsd_msghdr *msg = (struct fbsd_msghdr *) f->rsi, m2;
	struct fbsd_iovec one;
	uint8_t abuf[ADDR_MAX];
	size_t total = 0, done, n;
	char *data = NULL, ctl[CTL_MAX];
	message m;
	int flags, i, r, len, oflags;

	if ((r = msg_flags_in(f->rdx, &flags)) != 0)
		return r;
	if (msg->msg_iovlen < 0 || msg->msg_iovlen > 1024)
		return 40;		/* EMSGSIZE */
	m2 = *msg;
	if (call == VFS_SENDMSG)
		m2.msg_name = (void *) addr_in(msg->msg_name, msg->msg_namelen,
		    abuf);
	if (msg->msg_control != NULL && msg->msg_controllen > 0) {
		if (call == VFS_SENDMSG) {
			if ((len = ctl_in(msg, ctl)) < 0)
				return FBSD_EINVAL;
			m2.msg_controllen = (uint32_t) len;
		} else if (msg->msg_controllen > CTL_MAX)
			m2.msg_controllen = CTL_MAX;
		m2.msg_control = ctl;
	}
	if (msg->msg_iovlen > 1) {
		for (i = 0; i < msg->msg_iovlen; i++)
			total += msg->msg_iov[i].len;
		if (total > 0 && (data = shim_buf_get(total)) == NULL)
			return FBSD_ENOMEM;
		if (call == VFS_SENDMSG)
			for (i = 0, done = 0; i < msg->msg_iovlen; i++) {
				memcpy(data + done, msg->msg_iov[i].base,
				    msg->msg_iov[i].len);
				done += msg->msg_iov[i].len;
			}
		one.base = data;
		one.len = total;
		m2.msg_iov = &one;
		m2.msg_iovlen = 1;
	}
	memset(&m, 0, sizeof(m));
	m.m_lc_vfs_sockmsg.fd = (int) f->rdi;
	m.m_lc_vfs_sockmsg.msgbuf = (vir_bytes) &m2;
	m.m_lc_vfs_sockmsg.flags = flags;
	r = sock_call(call, &m, &f->result);
	if (r == 0 && call == VFS_RECVMSG) {
		if (data != NULL)
			for (i = 0, done = 0; i < msg->msg_iovlen &&
			    done < f->result; i++) {
				n = msg->msg_iov[i].len;
				if (n > f->result - done)
					n = f->result - done;
				memcpy(msg->msg_iov[i].base, data + done, n);
				done += n;
			}
		msg->msg_namelen = m2.msg_namelen;
		addr_out(msg->msg_name, msg->msg_namelen);
		oflags = msg_flags_out(m2.msg_flags);
		if (m2.msg_control == ctl)
			ctl_out(msg, ctl, m2.msg_controllen, &oflags);
		else
			msg->msg_controllen = m2.msg_controllen;
		msg->msg_flags = oflags;
	}
	if (data != NULL)
		shim_buf_put(data, total);
	return r;
}

int sys_sendmsg(struct shim_frame *f) { return msg_call(f, VFS_SENDMSG); }
int sys_recvmsg(struct shim_frame *f) { return msg_call(f, VFS_RECVMSG); }

/* shutdown(int s, int how) */
int
sys_shutdown(struct shim_frame *f)
{
	message m;

	memset(&m, 0, sizeof(m));
	m.m_lc_vfs_shutdown.fd = (int) f->rdi;
	m.m_lc_vfs_shutdown.how = (int) f->rsi;
	return sock_call(VFS_SHUTDOWN, &m, &f->result);
}
