/*
 * File calls of the FreeBSD shim. The shim translates the flags and the
 * structures of FreeBSD (struct stat, struct dirent, open flags) to those
 * of MINIX.
 *
 * A FreeBSD program sees the files of FreeBSD in FBSD_ROOT first: the
 * lookup of an absolute path that does not make a file tries
 * FBSD_ROOT/path, and then path.
 */
#include "shim.h"

#include <sys/stat.h>
#include <sys/dirent.h>
#include <sys/statvfs.h>
#include <sys/mman.h>
#include <fcntl.h>
#include <limits.h>
#include <minix/callnr.h>
#include <minix/com.h>

/* The size of the buffer of readv, writev and copy_file_range. */
#define RWV_BUF		4096

#define FBSD_AT_FDCWD		(-100)	/* the same as AT_FDCWD of MINIX */

/* The open flags of FreeBSD that differ from those of MINIX. The flags in
 * FBSD_O_SAME have the same values.
 */
#define FBSD_O_SAME	(O_ACCMODE | O_NONBLOCK | O_APPEND | O_SHLOCK | \
	O_EXLOCK | O_ASYNC | O_SYNC | O_NOFOLLOW | O_CREAT | O_TRUNC | O_EXCL | \
	O_NOCTTY)
#define FBSD_O_DIRECT		0x00010000
#define FBSD_O_EXEC		0x00040000
#define FBSD_O_TTY_INIT		0x00080000
#define FBSD_O_VERIFY		0x00200000
#define FBSD_O_PATH		0x00400000
#define FBSD_O_RESOLVE_BENEATH	0x00800000
#define FBSD_O_DSYNC		0x01000000
#define FBSD_O_EMPTY_PATH	0x02000000

static int
open_flags(uint64_t ff, int *flags)
{
	int f = (int) (ff & FBSD_O_SAME);

	if (ff & (FBSD_O_PATH | FBSD_O_RESOLVE_BENEATH | FBSD_O_EMPTY_PATH))
		return FBSD_EINVAL;
	if (ff & FBSD_O_DIRECT)
		f |= O_DIRECT;
	if (ff & FBSD_O_DIRECTORY)
		f |= O_DIRECTORY;
	if (ff & FBSD_O_EXEC)
		f |= O_SEARCH;
	if (ff & FBSD_O_CLOEXEC)
		f |= O_CLOEXEC;
	if (ff & FBSD_O_DSYNC)
		f |= O_DSYNC;
	*flags = f;
	return 0;
}

static uint64_t
fbsd_open_flags(int f)
{
	uint64_t ff = (uint64_t) (f & FBSD_O_SAME);

	if (f & O_DIRECT)
		ff |= FBSD_O_DIRECT;
	if (f & O_DIRECTORY)
		ff |= FBSD_O_DIRECTORY;
	if (f & O_CLOEXEC)
		ff |= FBSD_O_CLOEXEC;
	if (f & O_DSYNC)
		ff |= FBSD_O_DSYNC;
	return ff;
}


/* Send the VFS request 'm' of the path call 'call'. The first path starts
 * in the directory 'dirfd1', the second path (of VFS_LINK and VFS_RENAME)
 * in 'dirfd2'. An absolute path does not use its directory.
 */
static int
vfs_at2(int call, message *m, int dirfd1, int dirfd2, int flags,
	uint64_t *result)
{
	message am;

	if (dirfd1 == FBSD_AT_FDCWD && dirfd2 == FBSD_AT_FDCWD && flags == 0 &&
	    call != VFS_LINK)
		return shim_call(VFS_PROC_NR, call, m, result);
	m->m_type = call;
	memset(&am, 0, sizeof(am));
	am.m_lc_vfs_at.call = call;
	am.m_lc_vfs_at.dirfd1 = dirfd1;
	am.m_lc_vfs_at.dirfd2 = dirfd2;
	am.m_lc_vfs_at.flags = flags;
	am.m_lc_vfs_at.msg = (vir_bytes) m;
	return shim_call(VFS_PROC_NR, VFS_AT, &am, result);
}

static int
vfs_at(int call, message *m, int dirfd, int flags, uint64_t *result)
{
	return vfs_at2(call, m, dirfd, FBSD_AT_FDCWD, flags, result);
}

/* A path call. 'fill' puts the path 'path' into the message. 'compat'
 * tells how to look up an absolute path (PATH_NATIVE, PATH_COMPAT or
 * PATH_CREATE, below). A relative path from a descriptor of the root
 * directory is an absolute path: programs such as pkg open "/" and look up
 * the files from it.
 */
typedef void (*fill_t)(message *m, const char *path, void *arg);

static int
is_root_fd(int fd)
{
	struct stat st, root;

	return shim_fstat(fd, &st) == 0 && S_ISDIR(st.st_mode) &&
	    shim_stat("/", &root) == 0 &&
	    st.st_dev == root.st_dev && st.st_ino == root.st_ino;
}

/* Read the symbolic link 'path' (no lookup in FBSD_ROOT) into 'link'.
 * Return the length, or a negative FreeBSD error.
 */
static int
read_link(const char *path, char *link, size_t size)
{
	message m;
	uint64_t res;
	size_t len = strlen(path) + 1;
	int r;

	memset(&m, 0, sizeof(m));
	m.m_lc_vfs_readlink.name = (vir_bytes) path;
	m.m_lc_vfs_readlink.namelen = len;
	m.m_lc_vfs_readlink.buf = (vir_bytes) link;
	m.m_lc_vfs_readlink.bufsize = size - 1;
	if ((r = shim_call(VFS_PROC_NR, VFS_READLINK, &m, &res)) != 0)
		return -r;
	link[res] = '\0';
	return (int) res;
}

/* The path of FBSD_ROOT without symbolic links: FBSD_ROOT is a link to
 * /usr/compat/freebsd, because the root file system is small. A FreeBSD
 * program can get that path from realpath(3) of FBSD_ROOT (pkg -r does).
 */
static const char *
real_root(void)
{
	static char root[PATH_MAX];

	if (root[0] == '\0' && (read_link(FBSD_ROOT, root, sizeof(root)) <= 0 ||
	    root[0] != '/'))
		strcpy(root, FBSD_ROOT);
	return root;
}

/* Does 'path' start with the directory 'dir', or is it 'dir'? */
static int
path_under(const char *path, const char *dir)
{
	size_t len = strlen(dir);

	return strncmp(path, dir, len) == 0 &&
	    (path[len] == '\0' || path[len] == '/');
}

/* Is the absolute path 'path' FBSD_ROOT, its real path, or a file in them?
 * Such a path names the FreeBSD root itself: a lookup in FBSD_ROOT first is
 * wrong for it. With 'above' set, a directory above the real path (other
 * than "/") counts too: a new directory in FBSD_ROOT with that name (a
 * mkdir of each part of the real path) made a second FreeBSD tree in the
 * first, and the real path then named the second tree.
 */
static int
root_itself(const char *path, int above)
{
	const char *root = real_root();
	size_t len = strlen(path);

	if (path_under(path, FBSD_ROOT) || path_under(path, root))
		return 1;
	while (len > 1 && path[len - 1] == '/')
		len--;
	return above && len > 1 && strncmp(root, path, len) == 0 &&
	    root[len] == '/';
}

/* 'buf' holds FBSD_ROOT and an absolute path, and its lookup failed. VFS
 * looks up the target of an absolute symbolic link in the root of MINIX,
 * but a link in FBSD_ROOT means a target in FBSD_ROOT, as on FreeBSD.
 * Replace the first absolute link of the path (the last component only if
 * 'follow_last' is set) with FBSD_ROOT and its target, as many times as
 * necessary. Return 1 if 'buf' changed, 0 if not.
 */
int
compat_resolve(char *buf, size_t size, int follow_last)
{
	char link[PATH_MAX], tmp[PATH_MAX];
	size_t rlen = sizeof(FBSD_ROOT) - 1, llen, tlen;
	char *p, *end;
	int changed = 0, loops, n;

	for (loops = 0; loops < _POSIX_SYMLOOP_MAX; loops++) {
		for (p = buf + rlen; *p == '/'; p = end) {
			for (end = p + 1; *end != '\0' && *end != '/'; end++)
				;
			if (*end == '\0')
				end = NULL;
			if (end == NULL && !follow_last)
				return changed;
			if (end != NULL)
				*end = '\0';
			n = read_link(buf, link, sizeof(link));
			if (end != NULL)
				*end = '/';
			if (n == -FBSD_ENOENT || n == -FBSD_ENOTDIR)
				return changed;
			if (n > 0 && link[0] == '/')
				break;
			if (end == NULL)
				return changed;
		}
		if (*p != '/')
			return changed;
		/* Replace buf up to 'end' with FBSD_ROOT and the target. */
		llen = strlen(link);
		tlen = end != NULL ? strlen(end) : 0;
		if (rlen + llen + tlen + 1 > sizeof(tmp) || rlen + llen + tlen +
		    1 > size)
			return changed;
		memcpy(tmp, FBSD_ROOT, rlen);
		memcpy(tmp + rlen, link, llen);
		memcpy(tmp + rlen + llen, end != NULL ? end : "", tlen + 1);
		memcpy(buf, tmp, rlen + llen + tlen + 1);
		changed = 1;
	}
	return changed;
}

/* 'buf' holds a path of MINIX. While its last component is a symbolic
 * link, replace it with the target of the link: an absolute target is in
 * FBSD_ROOT if 'buf' is, a relative target is in the directory of the
 * link. Return 0, or a FreeBSD error.
 */
int
compat_follow(char *buf, size_t size)
{
	char link[PATH_MAX], tmp[PATH_MAX];
	size_t rlen = sizeof(FBSD_ROOT) - 1, llen, dlen;
	int loops, n, in_root;

	for (loops = 0; loops < _POSIX_SYMLOOP_MAX; loops++) {
		n = read_link(buf, link, sizeof(link));
		if (n < 0)
			return n == -FBSD_EINVAL ? 0 : -n;
		llen = (size_t) n;
		in_root = strncmp(buf, FBSD_ROOT, rlen) == 0 &&
		    buf[rlen] == '/';
		if (link[0] == '/') {
			dlen = in_root ? rlen : 0;
			memcpy(tmp, FBSD_ROOT, dlen);
		} else {
			for (dlen = strlen(buf); dlen > 0 && buf[dlen - 1] !=
			    '/'; dlen--)
				;
			memcpy(tmp, buf, dlen);
		}
		if (dlen + llen + 1 > sizeof(tmp) || dlen + llen + 1 > size)
			return FBSD_ENAMETOOLONG;
		memcpy(tmp + dlen, link, llen + 1);
		memcpy(buf, tmp, dlen + llen + 1);
	}
	return FBSD_ELOOP;
}

/* The directories of shared libraries. A path in them that is not in
 * FBSD_ROOT does not fall back to MINIX: the dynamic linker looks for a
 * library in /lib and /usr/lib before /usr/local/lib, and must not load a
 * MINIX library of the same name (libffi.so.8).
 */
static int
compat_only(const char *path)
{
	static const char *const dirs[] = { "/lib/", "/usr/lib/", "/libexec/",
	    "/usr/local/lib/" };
	size_t i, len;

	for (i = 0; i < sizeof(dirs) / sizeof(dirs[0]); i++) {
		len = strlen(dirs[i]);
		if (strncmp(path, dirs[i], len) == 0)
			return 1;
	}
	return 0;
}

/* The kinds of lookup of path_call(). */
#define PATH_NATIVE	0	/* only the path */
#define PATH_COMPAT	1	/* FBSD_ROOT/path first, then the path */
#define PATH_CREATE	2	/* FBSD_ROOT/path if its directory exists */

/* Put FBSD_ROOT and the absolute path 'path' in 'buf'. Return 0 if they
 * do not fit, else 1.
 */
static int
compat_join(char *buf, size_t size, const char *path)
{
	size_t rlen = sizeof(FBSD_ROOT) - 1, plen = strlen(path);

	if (path[0] != '/' || path[1] == '\0' || rlen + plen + 1 > size)
		return 0;
	memcpy(buf, FBSD_ROOT, rlen);
	memcpy(buf + rlen, path, plen + 1);
	return 1;
}

/* The path that a new file 'path' gets: FBSD_ROOT/path if the directory of
 * the new file exists in FBSD_ROOT, as for FreeBSD's Linux emulation, else
 * 'path'. A program that makes /var/lib/dbus/machine-id makes it in the
 * FreeBSD tree; a program that makes /tmp/x makes it in /tmp of MINIX.
 */
static const char *
create_path(const char *path, char *buf, size_t size)
{
	struct stat st;
	char *slash, *p;
	int r;

	if (root_itself(path, 1) || !compat_join(buf, size, path))
		return path;
	for (slash = NULL, p = buf + sizeof(FBSD_ROOT) - 1; *p != '\0'; p++)
		if (*p == '/' && p[1] != '\0')
			slash = p;
	if (slash == buf + sizeof(FBSD_ROOT) - 1)
		return path;	/* a new entry in the FreeBSD root itself */
	*slash = '\0';
	r = shim_stat(buf, &st);
	*slash = '/';
	return r == 0 && S_ISDIR(st.st_mode) ? buf : path;
}

/* The absolute path of 'path' if it is relative to 'dirfd', a descriptor of
 * the root directory: "/" and 'path' in 'buf'. Else 'path'.
 */
static const char *
root_path(const char *path, int dirfd, char *buf, size_t size)
{
	size_t len = strlen(path);

	if (path[0] == '/' || path[0] == '\0' || dirfd == FBSD_AT_FDCWD ||
	    len + 2 > size || !is_root_fd(dirfd))
		return path;
	buf[0] = '/';
	memcpy(buf + 1, path, len + 1);
	return buf;
}

static int
path_call(int call, const char *path, int dirfd, int flags, int compat,
	fill_t fill, void *arg, message *m, uint64_t *result)
{
	char buf[PATH_MAX];
	size_t rlen, plen;
	message save;
	int r, root_rel;

#ifdef SHIM_TRACE
	shim_log_path(path);
#endif
	if (dirfd != FBSD_AT_FDCWD && path[0] == '/')
		dirfd = FBSD_AT_FDCWD;
	if (compat == PATH_CREATE) {
		char abs[PATH_MAX];

		path = root_path(path, dirfd, abs, sizeof(abs));
		if (path[0] == '/') {
			path = create_path(path, buf, sizeof(buf));
			dirfd = FBSD_AT_FDCWD;
		}
		fill(m, path, arg);
		return vfs_at(call, m, dirfd, flags, result);
	}
	root_rel = compat && dirfd != FBSD_AT_FDCWD && path[0] != '\0' &&
	    is_root_fd(dirfd);
	if (compat && ((path[0] == '/' && path[1] != '\0' &&
	    !root_itself(path, 0)) || root_rel)) {
		rlen = sizeof(FBSD_ROOT) - 1;
		plen = strlen(path);
		if (rlen + plen + 1 < sizeof(buf)) {
			memcpy(buf, FBSD_ROOT, rlen);
			if (root_rel)
				buf[rlen++] = '/';
			memcpy(buf + rlen, path, plen + 1);
			save = *m;
			fill(m, buf, arg);
			r = vfs_at(call, m, dirfd, flags, result);
			if (r != FBSD_ENOENT && r != FBSD_ENOTDIR)
				return r;
			*m = save;
			if (compat_resolve(buf, sizeof(buf),
			    call != VFS_LSTAT && call != VFS_READLINK)) {
				fill(m, buf, arg);
				r = vfs_at(call, m, FBSD_AT_FDCWD, flags,
				    result);
				if (r != FBSD_ENOENT && r != FBSD_ENOTDIR)
					return r;
				*m = save;
			}
			if (!root_rel && compat_only(path))
				return r;
		}
	}
	fill(m, path, arg);
	return vfs_at(call, m, dirfd, flags, result);
}

static void
fill_path(message *m, const char *path, void *arg)
{
	size_t len = strlen(path) + 1;

	(void) arg;
	m->m_lc_vfs_path.len = len;
	m->m_lc_vfs_path.name = (vir_bytes) path;
	if (len <= M_PATH_STRING_MAX)
		memcpy(m->m_lc_vfs_path.buf, path, len);
}

static void
fill_creat(message *m, const char *path, void *arg)
{
	(void) arg;
	m->m_lc_vfs_creat.len = strlen(path) + 1;
	m->m_lc_vfs_creat.name = (vir_bytes) path;
}

static void
fill_stat(message *m, const char *path, void *arg)
{
	m->m_lc_vfs_stat.len = strlen(path) + 1;
	m->m_lc_vfs_stat.name = (vir_bytes) path;
	m->m_lc_vfs_stat.buf = (vir_bytes) arg;
}

static void
fill_readlink(message *m, const char *path, void *arg)
{
	(void) arg;
	m->m_lc_vfs_readlink.namelen = strlen(path) + 1;
	m->m_lc_vfs_readlink.name = (vir_bytes) path;
}

static int
do_open(struct shim_frame *f, int dirfd, const char *path, uint64_t fflags,
	int mode)
{
	message m;
	int flags, r;

	if ((r = open_flags(fflags, &flags)) != 0)
		return r;
	memset(&m, 0, sizeof(m));
	if (flags & O_CREAT) {
		m.m_lc_vfs_creat.flags = flags;
		m.m_lc_vfs_creat.mode = mode;
		return path_call(VFS_CREAT, path, dirfd, 0, PATH_CREATE,
		    fill_creat, NULL, &m, &f->result);
	}
	m.m_lc_vfs_path.flags = flags;
	return path_call(VFS_OPEN, path, dirfd, 0, PATH_COMPAT, fill_path,
	    NULL, &m, &f->result);
}

/* open(const char *path, int flags, mode_t mode) */
int
sys_open(struct shim_frame *f)
{
	return do_open(f, FBSD_AT_FDCWD, (const char *) f->rdi, f->rsi,
	    (int) f->rdx);
}

/* openat(int fd, const char *path, int flags, mode_t mode) */
int
sys_openat(struct shim_frame *f)
{
	return do_open(f, (int) f->rdi, (const char *) f->rsi, f->rdx,
	    (int) f->r10);
}

/* close(int fd) */
int
sys_close(struct shim_frame *f)
{
	message m;

	shim_procdesc_close((int) f->rdi);
	memset(&m, 0, sizeof(m));
	m.m_lc_vfs_close.fd = (int) f->rdi;
	return shim_call(VFS_PROC_NR, VFS_CLOSE, &m, &f->result);
}

static int
rw(struct shim_frame *f, int type, int pos)
{
	message m;

	memset(&m, 0, sizeof(m));
	m.m_lc_vfs_readwrite.fd = (int) f->rdi;
	m.m_lc_vfs_readwrite.buf = (vir_bytes) f->rsi;
	m.m_lc_vfs_readwrite.len = (size_t) f->rdx;
	if (pos) {
		m.m_lc_vfs_readwrite.pos = (off_t) f->r10;
		m.m_lc_vfs_readwrite.flags = VFS_RW_POS;
	}
	return shim_call(VFS_PROC_NR, type, &m, &f->result);
}

int sys_read(struct shim_frame *f) { return rw(f, VFS_READ, 0); }
int sys_write(struct shim_frame *f) { return rw(f, VFS_WRITE, 0); }
int sys_pread(struct shim_frame *f) { return rw(f, VFS_READ, 1); }
int sys_pwrite(struct shim_frame *f) { return rw(f, VFS_WRITE, 1); }

/* readv() and writev(). A transfer of at most RWV_BUF bytes is one call
 * through a buffer: a write to a pipe then is atomic, as on FreeBSD. A
 * larger transfer is one call for each part, and a short transfer ends
 * it.
 */
static int
rwv(struct shim_frame *f, int type)
{
	const uint64_t *iov = (const uint64_t *) f->rsi;
	int n = (int) f->rdx;
	struct shim_frame one;
	char buf[RWV_BUF];
	uint64_t total = 0, len, done;
	int i, r;

	if (n < 0 || n > 1024)
		return FBSD_EINVAL;
	for (i = 0; i < n; i++) {
		if ((len = total + iov[2 * i + 1]) < total)
			return FBSD_EINVAL;
		total = len;
	}
	if (total <= RWV_BUF) {
		if (type == VFS_WRITE)
			for (i = 0, len = 0; i < n; i++) {
				memcpy(buf + len, (void *) iov[2 * i],
				    iov[2 * i + 1]);
				len += iov[2 * i + 1];
			}
		one = *f;
		one.rsi = (uint64_t) buf;
		one.rdx = total;
		if ((r = rw(&one, type, 0)) != 0)
			return r;
		if (type == VFS_READ)
			for (i = 0, done = 0; i < n && done < one.result; i++) {
				len = iov[2 * i + 1];
				if (len > one.result - done)
					len = one.result - done;
				memcpy((void *) iov[2 * i], buf + done, len);
				done += len;
			}
		f->result = one.result;
		return 0;
	}
	total = 0;
	for (i = 0; i < n; i++) {
		if (iov[2 * i + 1] == 0)
			continue;
		one = *f;
		one.rsi = iov[2 * i];
		one.rdx = iov[2 * i + 1];
		if ((r = rw(&one, type, 0)) != 0) {
			if (total > 0)
				break;
			return r;
		}
		total += one.result;
		if (one.result < iov[2 * i + 1])
			break;
	}
	f->result = total;
	return 0;
}

int sys_readv(struct shim_frame *f) { return rwv(f, VFS_READ); }
int sys_writev(struct shim_frame *f) { return rwv(f, VFS_WRITE); }

/* lseek(int fd, off_t offset, int whence) */
int
sys_lseek(struct shim_frame *f)
{
	message m;
	int r;

	memset(&m, 0, sizeof(m));
	m.m_lc_vfs_lseek.fd = (int) f->rdi;
	m.m_lc_vfs_lseek.offset = (off_t) f->rsi;
	m.m_lc_vfs_lseek.whence = (int) f->rdx;
	if ((r = shim_call(VFS_PROC_NR, VFS_LSEEK, &m, &f->result)) != 0)
		return r;
	f->result = (uint64_t) m.m_vfs_lc_lseek.offset;
	return 0;
}

/* The struct stat of FreeBSD 12 and later. */
struct fbsd_stat {
	uint64_t st_dev;
	uint64_t st_ino;
	uint64_t st_nlink;
	uint16_t st_mode;
	int16_t st_bsdflags;
	uint32_t st_uid;
	uint32_t st_gid;
	int32_t st_padding1;
	uint64_t st_rdev;
	int64_t st_atim[2];
	int64_t st_mtim[2];
	int64_t st_ctim[2];
	int64_t st_birthtim[2];
	int64_t st_size;
	int64_t st_blocks;
	int32_t st_blksize;
	uint32_t st_flags;
	uint64_t st_gen;
	uint64_t st_filerev;
	uint64_t st_spare[9];
};

static void
stat_out(const struct stat *st, struct fbsd_stat *fs)
{
	memset(fs, 0, sizeof(*fs));
	fs->st_dev = st->st_dev;
	fs->st_ino = st->st_ino;
	fs->st_nlink = st->st_nlink;
	fs->st_mode = st->st_mode;
	fs->st_uid = st->st_uid;
	fs->st_gid = st->st_gid;
	fs->st_rdev = st->st_rdev;
	fs->st_atim[0] = st->st_atim.tv_sec;
	fs->st_atim[1] = st->st_atim.tv_nsec;
	fs->st_mtim[0] = st->st_mtim.tv_sec;
	fs->st_mtim[1] = st->st_mtim.tv_nsec;
	fs->st_ctim[0] = st->st_ctim.tv_sec;
	fs->st_ctim[1] = st->st_ctim.tv_nsec;
	fs->st_birthtim[0] = st->st_birthtim.tv_sec;
	fs->st_birthtim[1] = st->st_birthtim.tv_nsec;
	fs->st_size = st->st_size;
	fs->st_blocks = st->st_blocks;
	fs->st_blksize = st->st_blksize;
	fs->st_flags = st->st_flags;
	fs->st_gen = st->st_gen;
}

/* fstat(int fd, struct stat *sb) */
int
sys_fstat(struct shim_frame *f)
{
	struct stat st;
	message m;
	int r;

	memset(&m, 0, sizeof(m));
	m.m_lc_vfs_fstat.fd = (int) f->rdi;
	m.m_lc_vfs_fstat.buf = (vir_bytes) &st;
	if ((r = shim_call(VFS_PROC_NR, VFS_FSTAT, &m, &f->result)) != 0)
		return r;
	stat_out(&st, (struct fbsd_stat *) f->rsi);
	f->result = 0;
	return 0;
}

/* The MINIX stat of 'path', for other parts of the shim. */
int
shim_stat(const char *path, struct stat *st)
{
	message m;
	uint64_t res;

	memset(&m, 0, sizeof(m));
	return path_call(VFS_STAT, path, FBSD_AT_FDCWD, 0, PATH_NATIVE,
	    fill_stat, st, &m, &res);
}

/* lstat(2) of the MINIX path 'path' */
static int
shim_lstat(const char *path, struct stat *st)
{
	message m;
	uint64_t res;

	memset(&m, 0, sizeof(m));
	return path_call(VFS_LSTAT, path, FBSD_AT_FDCWD, 0, PATH_NATIVE,
	    fill_stat, st, &m, &res);
}

/* The MINIX stat of the open file 'fd'. */
int
shim_fstat(int fd, struct stat *st)
{
	message m;
	uint64_t res;

	memset(&m, 0, sizeof(m));
	m.m_lc_vfs_fstat.fd = fd;
	m.m_lc_vfs_fstat.buf = (vir_bytes) st;
	return shim_call(VFS_PROC_NR, VFS_FSTAT, &m, &res);
}

#define FBSD_AT_SYMLINK_NOFOLLOW	0x200
#define FBSD_AT_EACCESS			0x100

/* fstatat(int fd, const char *path, struct stat *buf, int flag) */
int
sys_fstatat(struct shim_frame *f)
{
	struct stat st;
	message m;
	int r;

	if (f->r10 & ~(uint64_t) FBSD_AT_SYMLINK_NOFOLLOW)
		return FBSD_EINVAL;
	memset(&m, 0, sizeof(m));
	if ((r = path_call((f->r10 & FBSD_AT_SYMLINK_NOFOLLOW) ? VFS_LSTAT :
	    VFS_STAT, (const char *) f->rsi, (int) f->rdi, 0, PATH_COMPAT,
	    fill_stat, &st, &m, &f->result)) != 0)
		return r;
	stat_out(&st, (struct fbsd_stat *) f->rdx);
	f->result = 0;
	return 0;
}

static int
do_access(struct shim_frame *f, int dirfd, const char *path, int mode,
	int flags)
{
	message m;

	if (flags & ~FBSD_AT_EACCESS)
		return FBSD_EINVAL;
	memset(&m, 0, sizeof(m));
	m.m_lc_vfs_path.mode = mode;
	return path_call(VFS_ACCESS, path, dirfd, flags, PATH_COMPAT,
	    fill_path, NULL, &m, &f->result);
}

/* access(const char *path, int amode) */
int
sys_access(struct shim_frame *f)
{
	return do_access(f, FBSD_AT_FDCWD, (const char *) f->rdi,
	    (int) f->rsi, 0);
}

/* eaccess(const char *path, int amode): access with the effective ids */
int
sys_eaccess(struct shim_frame *f)
{
	return do_access(f, FBSD_AT_FDCWD, (const char *) f->rdi,
	    (int) f->rsi, FBSD_AT_EACCESS);
}

/* faccessat(int fd, const char *path, int mode, int flag) */
int
sys_faccessat(struct shim_frame *f)
{
	return do_access(f, (int) f->rdi, (const char *) f->rsi, (int) f->rdx,
	    (int) f->r10);
}

static int
do_readlink(struct shim_frame *f, int dirfd, const char *path, char *buf,
	size_t size)
{
	message m;

	memset(&m, 0, sizeof(m));
	m.m_lc_vfs_readlink.buf = (vir_bytes) buf;
	m.m_lc_vfs_readlink.bufsize = size;
	return path_call(VFS_READLINK, path, dirfd, 0, PATH_COMPAT,
	    fill_readlink, NULL, &m, &f->result);
}

/* readlink(const char *path, char *buf, size_t count) */
int
sys_readlink(struct shim_frame *f)
{
	return do_readlink(f, FBSD_AT_FDCWD, (const char *) f->rdi,
	    (char *) f->rsi, f->rdx);
}

/* readlinkat(int fd, const char *path, char *buf, size_t bufsize) */
int
sys_readlinkat(struct shim_frame *f)
{
	return do_readlink(f, (int) f->rdi, (const char *) f->rsi,
	    (char *) f->rdx, f->r10);
}

#define FBSD_F_DUPFD		0
#define FBSD_F_GETFD		1
#define FBSD_F_SETFD		2
#define FBSD_F_GETFL		3
#define FBSD_F_SETFL		4
#define FBSD_F_GETOWN		5
#define FBSD_F_SETOWN		6
#define FBSD_F_GETLK		11
#define FBSD_F_SETLK		12
#define FBSD_F_SETLKW		13
#define FBSD_F_DUP2FD		10
#define FBSD_F_DUPFD_CLOEXEC	17
#define FBSD_F_DUP2FD_CLOEXEC	18
#define FBSD_F_DUP3FD		24	/* the descriptor flags are above bit 16 */
#define FBSD_F_DUP3FD_SHIFT	16
#define FBSD_FD_CLOEXEC		1

static int dup_to(uint64_t, uint64_t, int, uint64_t *);
#define FBSD_F_ISUNIONSTACK	21
#define FBSD_F_ADD_SEALS	19	/* the same number and seals on MINIX */
#define FBSD_F_GET_SEALS	20

/* fcntl in VFS, with the MINIX command and flags */
int
vfs_fcntl(int fd, int cmd, int arg_int, vir_bytes arg_ptr, uint64_t *result)
{
	message m;

	memset(&m, 0, sizeof(m));
	m.m_lc_vfs_fcntl.fd = fd;
	m.m_lc_vfs_fcntl.cmd = cmd;
	m.m_lc_vfs_fcntl.arg_int = arg_int;
	m.m_lc_vfs_fcntl.arg_ptr = arg_ptr;
	return shim_call(VFS_PROC_NR, VFS_FCNTL, &m, result);
}

/* fcntl(int fd, int cmd, long arg). The struct flock of FreeBSD starts with
 * the struct flock of MINIX.
 */
int
sys_fcntl(struct shim_frame *f)
{
	int fd = (int) f->rdi, arg = (int) f->rdx, flags, r;

	/* dup3(2) of the FreeBSD C library */
	if ((f->rsi & ((1U << FBSD_F_DUP3FD_SHIFT) - 1)) == FBSD_F_DUP3FD) {
		flags = (int) (f->rsi >> FBSD_F_DUP3FD_SHIFT);
		if (flags & ~FBSD_FD_CLOEXEC)
			return FBSD_EINVAL;
		return dup_to(f->rdi, f->rdx, flags & FBSD_FD_CLOEXEC,
		    &f->result);
	}
	switch (f->rsi) {
	case FBSD_F_DUP2FD:
		return dup_to(f->rdi, f->rdx, 0, &f->result);
	case FBSD_F_DUP2FD_CLOEXEC:
		return dup_to(f->rdi, f->rdx, 1, &f->result);
	case FBSD_F_DUPFD:
		return vfs_fcntl(fd, F_DUPFD, arg, 0, &f->result);
	case FBSD_F_DUPFD_CLOEXEC:
		return vfs_fcntl(fd, F_DUPFD_CLOEXEC, arg, 0, &f->result);
	case FBSD_F_GETFD:
		return vfs_fcntl(fd, F_GETFD, 0, 0, &f->result);
	case FBSD_F_SETFD:
		return vfs_fcntl(fd, F_SETFD, arg, 0, &f->result);
	case FBSD_F_GETFL:
		if ((r = vfs_fcntl(fd, F_GETFL, 0, 0, &f->result)) != 0)
			return r;
		f->result = fbsd_open_flags((int) f->result);
		return 0;
	case FBSD_F_SETFL:
		if ((r = open_flags((uint64_t) (unsigned int) arg, &flags)) != 0)
			return r;
		return vfs_fcntl(fd, F_SETFL, flags, 0, &f->result);
	case FBSD_F_GETOWN:
		return vfs_fcntl(fd, F_GETOWN, 0, 0, &f->result);
	case FBSD_F_SETOWN:
		return vfs_fcntl(fd, F_SETOWN, arg, 0, &f->result);
	case FBSD_F_GETLK:
		return vfs_fcntl(fd, F_GETLK, 0, f->rdx, &f->result);
	case FBSD_F_SETLK:
		return vfs_fcntl(fd, F_SETLK, 0, f->rdx, &f->result);
	case FBSD_F_SETLKW:
		return vfs_fcntl(fd, F_SETLKW, 0, f->rdx, &f->result);
	case FBSD_F_ADD_SEALS:
		return vfs_fcntl(fd, F_ADD_SEALS, (int) f->rdx, 0, &f->result);
	case FBSD_F_GET_SEALS:
		return vfs_fcntl(fd, F_GET_SEALS, 0, 0, &f->result);
	case FBSD_F_ISUNIONSTACK:
		/* fdopendir(3) asks it. MINIX-CS has no union mounts. */
		if ((r = vfs_fcntl(fd, F_GETFD, 0, 0, &f->result)) != 0)
			return r;
		f->result = 0;
		return 0;
	default:
		return FBSD_EINVAL;
	}
}

/* The rights of cap_rights_limit(2): CAPRIGHT(0, bit) in cr_rights[0]. */
#define FBSD_CAP_READ		0x1ULL
#define FBSD_CAP_WRITE		0x2ULL
#define FBSD_CAP_RIGHTS_VERSION(r)	((int) ((r)[0] >> 62))

/* cap_rights_limit(int fd, const cap_rights_t *rights). VFS removes the
 * right to read or to write from the descriptor of a regular file
 * (F_LIMIT_ACCESS); the other rights of Capsicum are not limited. Firefox
 * gives a read-only descriptor of shared memory to its child processes in
 * this way. A descriptor keeps at least the right to read. For a file that
 * is not a regular file the call gives ENOSYS, as on a FreeBSD kernel
 * without Capsicum.
 */
int
sys_cap_rights_limit(struct shim_frame *f)
{
	const uint64_t *rights = (const uint64_t *) f->rsi;
	int keep = 0, r;

	if (FBSD_CAP_RIGHTS_VERSION(rights) != 0)
		return FBSD_EINVAL;
	if (rights[0] & FBSD_CAP_READ)
		keep |= F_LIMIT_READ;
	if (rights[0] & FBSD_CAP_WRITE)
		keep |= F_LIMIT_WRITE;
	if (keep == 0)
		keep = F_LIMIT_READ;
	r = vfs_fcntl((int) f->rdi, F_LIMIT_ACCESS, keep, 0, &f->result);
	if (r == FBSD_EINVAL)
		return FBSD_ENOSYS;
	f->result = 0;
	return r;
}

/* dup(int fd) */
int
sys_dup(struct shim_frame *f)
{
	return vfs_fcntl((int) f->rdi, F_DUPFD, 0, 0, &f->result);
}

/* Make TO a copy of the descriptor FROM, as dup2(2) does: TO closes first
 * if it is open, but only if FROM is open. With CLOEXEC, TO gets
 * FD_CLOEXEC; a copy to the same descriptor sets it on FROM.
 */
static int
dup_to(uint64_t from64, uint64_t to64, int cloexec, uint64_t *result)
{
	message m;
	uint64_t res;
	int from = (int) from64, to = (int) to64, r;

	if (to < 0 || (uint64_t) to != to64 ||
	    (r = vfs_fcntl(from, F_GETFD, 0, 0, &res)) != 0)
		return FBSD_EBADF;
	if (from != to) {
		shim_procdesc_close(to);
		memset(&m, 0, sizeof(m));
		m.m_lc_vfs_close.fd = to;
		(void) shim_call(VFS_PROC_NR, VFS_CLOSE, &m, &res);
		if ((r = vfs_fcntl(from, cloexec ? F_DUPFD_CLOEXEC : F_DUPFD,
		    to, 0, &res)) != 0)
			return r == FBSD_EINVAL ? FBSD_EBADF : r;
		if ((int) res != to)
			return FBSD_EBADF;
	} else if (cloexec &&
	    (r = vfs_fcntl(to, F_SETFD, FD_CLOEXEC, 0, &res)) != 0)
		return r;
	*result = (uint64_t) to;
	return 0;
}

/* dup2(int from, int to) */
int
sys_dup2(struct shim_frame *f)
{
	return dup_to(f->rdi, f->rsi, 0, &f->result);
}

/* pipe2(int fildes[2], int flags) */
int
sys_pipe2(struct shim_frame *f)
{
	int *fds = (int *) f->rdi;
	message m;
	int flags, r;

	if (f->rsi & ~(uint64_t) (FBSD_O_CLOEXEC | O_NONBLOCK))
		return FBSD_EINVAL;
	if ((r = open_flags(f->rsi, &flags)) != 0)
		return r;
	memset(&m, 0, sizeof(m));
	m.m_lc_vfs_pipe2.flags = flags;
	m.m_lc_vfs_pipe2.oflags = flags;
	if ((r = shim_call(VFS_PROC_NR, VFS_PIPE2, &m, &f->result)) != 0)
		return r;
	fds[0] = m.m_vfs_lc_fdpair.fd0;
	fds[1] = m.m_vfs_lc_fdpair.fd1;
	f->result = 0;
	return 0;
}


/* getdirentries(int fd, char *buf, size_t nbytes, off_t *basep). A FreeBSD
 * entry is at most twice as long as the MINIX entry for the same name (16
 * bytes more, and a MINIX entry has 16 bytes or more). Thus the shim reads
 * at most nbytes / 2 bytes of MINIX entries into a buffer on the stack, and
 * all of them fit into 'buf'. *basep gets the position of the directory
 * before the call.
 */
int
sys_getdirentries(struct shim_frame *f)
{
	char mbuf[2048];
	char *out = (char *) f->rsi;
	size_t nbytes = f->rdx, used = 0, len, off, want;
	int64_t *basep = (int64_t *) f->r10;
	struct dirent *d;
	struct fbsd_dirent *fd;
	message m;
	uint64_t res, got;
	int r;

	if (basep != NULL) {
		memset(&m, 0, sizeof(m));
		m.m_lc_vfs_lseek.fd = (int) f->rdi;
		m.m_lc_vfs_lseek.whence = SEEK_CUR;
		if ((r = shim_call(VFS_PROC_NR, VFS_LSEEK, &m, &res)) != 0)
			return r;
		*basep = (int64_t) m.m_vfs_lc_lseek.offset;
	}

	want = nbytes / 2;
	if (want > sizeof(mbuf))
		want = sizeof(mbuf);
	memset(&m, 0, sizeof(m));
	m.m_lc_vfs_readwrite.fd = (int) f->rdi;
	m.m_lc_vfs_readwrite.buf = (vir_bytes) mbuf;
	m.m_lc_vfs_readwrite.len = want;
	if ((r = shim_call(VFS_PROC_NR, VFS_GETDENTS, &m, &got)) != 0)
		return r;

	for (off = 0; off < got && off < want; off += d->d_reclen) {
		d = (struct dirent *) (mbuf + off);
		if (d->d_reclen == 0 || d->d_namlen > 255)
			break;
		len = (FBSD_DIRENT_HDR + d->d_namlen + 1 + 7) & ~(size_t) 7;
		if (used + len > nbytes)
			break;
		fd = (struct fbsd_dirent *) (out + used);
		memset(fd, 0, len);
		fd->d_fileno = d->d_fileno;
		fd->d_reclen = (uint16_t) len;
		fd->d_type = d->d_type;
		fd->d_namlen = d->d_namlen;
		memcpy(fd->d_name, d->d_name, d->d_namlen);
		used += len;
	}
	f->result = used;
	return 0;
}

/* Find the entry of the directory 'dir' that is the file 'cur' (the same
 * device and inode). Write its name into 'name'.
 */
static int
dir_find(const char *dir, const struct stat *cur, char *name)
{
	char dbuf[2048], path[PATH_MAX];
	struct shim_frame of;
	struct dirent *d;
	struct stat st;
	message m;
	uint64_t got, res;
	size_t off, dlen = strlen(dir);
	int fd, r = FBSD_ENOENT;

	memset(&of, 0, sizeof(of));
	of.rdi = (uint64_t) dir;
	of.rsi = 0x00020000 | FBSD_O_CLOEXEC;	/* O_DIRECTORY of FreeBSD */
	if ((r = sys_open(&of)) != 0)
		return r;
	r = FBSD_ENOENT;
	fd = (int) of.result;
	while (r == FBSD_ENOENT) {
		memset(&m, 0, sizeof(m));
		m.m_lc_vfs_readwrite.fd = fd;
		m.m_lc_vfs_readwrite.buf = (vir_bytes) dbuf;
		m.m_lc_vfs_readwrite.len = sizeof(dbuf);
		if (shim_call(VFS_PROC_NR, VFS_GETDENTS, &m, &got) != 0 ||
		    got == 0)
			break;
		for (off = 0; off < got && r == FBSD_ENOENT;
		    off += d->d_reclen) {
			d = (struct dirent *) (dbuf + off);
			if (d->d_reclen == 0)
				break;
			if ((d->d_namlen == 1 && d->d_name[0] == '.') ||
			    (d->d_namlen == 2 && d->d_name[0] == '.' &&
			    d->d_name[1] == '.') ||
			    dlen + 1 + d->d_namlen + 1 > sizeof(path))
				continue;
			/* A mount point has a different inode in the
			 * directory: stat each entry.
			 */
			memcpy(path, dir, dlen);
			path[dlen] = '/';
			memcpy(path + dlen + 1, d->d_name, d->d_namlen + 1);
			if (shim_stat(path, &st) != 0 ||
			    st.st_dev != cur->st_dev || st.st_ino != cur->st_ino)
				continue;
			memcpy(name, d->d_name, d->d_namlen + 1);
			r = 0;
		}
	}
	memset(&m, 0, sizeof(m));
	m.m_lc_vfs_close.fd = fd;
	(void) shim_call(VFS_PROC_NR, VFS_CLOSE, &m, &res);
	return r;
}

/* __getcwd(char *buf, size_t size). The path of the working directory,
 * found up to the root with "..", as the MINIX libc does it but without
 * chdir. FBSD_ROOT is a root also: in FBSD_ROOT/usr/local the path is
 * /usr/local, as chdir("/usr/local") looks in FBSD_ROOT first.
 */
int
sys___getcwd(struct shim_frame *f)
{
	char *buf = (char *) f->rdi;
	size_t size = f->rsi, len;
	char up[PATH_MAX], name[NAME_MAX + 1], out[PATH_MAX];
	struct stat cur, above;
	struct stat froot;
	char *p = out + sizeof(out) - 1;
	size_t ulen = 1;
	int r, has_froot;

	*p = '\0';
	strcpy(up, ".");
	if ((r = shim_stat(up, &cur)) != 0)
		return r;
	has_froot = shim_stat(FBSD_ROOT, &froot) == 0;
	for (;;) {
		if (has_froot && cur.st_dev == froot.st_dev &&
		    cur.st_ino == froot.st_ino)
			break;
		if (ulen + 3 >= sizeof(up))
			return FBSD_ENAMETOOLONG;
		strcpy(up + ulen, ulen == 1 ? "." : "/..");
		ulen += ulen == 1 ? 1 : 3;
		if ((r = shim_stat(up, &above)) != 0)
			return r;
		if (above.st_dev == cur.st_dev && above.st_ino == cur.st_ino)
			break;
		if ((r = dir_find(up, &cur, name)) != 0)
			return r;
		len = strlen(name);
		if ((size_t) (p - out) < len + 1)
			return FBSD_ENAMETOOLONG;
		p -= len;
		memcpy(p, name, len);
		*--p = '/';
		cur = above;
	}
	if (*p == '\0')
		*--p = '/';
	len = strlen(p) + 1;
	if (len > size)
		return FBSD_ERANGE;
	memcpy(buf, p, len);
	f->result = 0;
	return 0;
}

static int
path_only(struct shim_frame *f, int call, const char *path, int dirfd,
	int flags, int mode)
{
	message m;

	int compat = PATH_NATIVE;

	if (call == VFS_MKDIR)
		compat = PATH_CREATE;
	else if (call == VFS_UNLINK || call == VFS_RMDIR || call == VFS_CHMOD)
		compat = PATH_COMPAT;
	memset(&m, 0, sizeof(m));
	m.m_lc_vfs_path.mode = mode;
	return path_call(call, path, dirfd, flags, compat, fill_path, NULL, &m,
	    &f->result);
}

/* chdir(const char *path). As for open, the lookup of an absolute path is
 * in FBSD_ROOT first.
 */
int
sys_chdir(struct shim_frame *f)
{
	message m;

	memset(&m, 0, sizeof(m));
	return path_call(VFS_CHDIR, (const char *) f->rdi, FBSD_AT_FDCWD, 0,
	    PATH_COMPAT, fill_path, NULL, &m, &f->result);
}

/* fchdir(int fd) */
int
sys_fchdir(struct shim_frame *f)
{
	message m;

	memset(&m, 0, sizeof(m));
	m.m_lc_vfs_fchdir.fd = (int) f->rdi;
	return shim_call(VFS_PROC_NR, VFS_FCHDIR, &m, &f->result);
}

/* unlink(const char *path) */
int
sys_unlink(struct shim_frame *f)
{
	return path_only(f, VFS_UNLINK, (const char *) f->rdi, FBSD_AT_FDCWD,
	    0, 0);
}

#define FBSD_AT_REMOVEDIR	0x800

/* unlinkat(int fd, const char *path, int flag) */
int
sys_unlinkat(struct shim_frame *f)
{
	if (f->rdx & ~(uint64_t) FBSD_AT_REMOVEDIR)
		return FBSD_EINVAL;
	return path_only(f, (f->rdx & FBSD_AT_REMOVEDIR) ? VFS_RMDIR :
	    VFS_UNLINK, (const char *) f->rsi, (int) f->rdi, 0, 0);
}

/* mkdir(const char *path, mode_t mode) */
int
sys_mkdir(struct shim_frame *f)
{
	return path_only(f, VFS_MKDIR, (const char *) f->rdi, FBSD_AT_FDCWD,
	    0, (int) f->rsi);
}

/* mkdirat(int fd, const char *path, mode_t mode) */
int
sys_mkdirat(struct shim_frame *f)
{
	return path_only(f, VFS_MKDIR, (const char *) f->rsi, (int) f->rdi,
	    0, (int) f->rdx);
}

/* umask(mode_t numask) */
int
sys_umask(struct shim_frame *f)
{
	message m;

	memset(&m, 0, sizeof(m));
	m.m_lc_vfs_umask.mask = (mode_t) f->rdi;
	return shim_call(VFS_PROC_NR, VFS_UMASK, &m, &f->result);
}

static int
at_dir(int dirfd, const char *path)
{
	return path[0] == '/' ? FBSD_AT_FDCWD : dirfd;
}

#define FBSD_AT_SYMLINK_FOLLOW	0x400

/* The calls with two paths: link, symlink and rename. VFS looks up only
 * the second path of symlink.
 */
static int
two_paths(struct shim_frame *f, int call, const char *p1, int fd1,
	const char *p2, int fd2, int flags)
{
	char buf1[PATH_MAX], buf2[PATH_MAX], abs1[PATH_MAX], abs2[PATH_MAX];
	struct stat st;
	message m;

	/* The existing file of link and rename is in FBSD_ROOT if it is
	 * there; the new name is a new file (create_path()).
	 */
	if (call != VFS_SYMLINK)
		p1 = root_path(p1, fd1, abs1, sizeof(abs1));
	p2 = root_path(p2, fd2, abs2, sizeof(abs2));
	if (call != VFS_SYMLINK && compat_join(buf1, sizeof(buf1), p1) &&
	    shim_lstat(buf1, &st) == 0)
		p1 = buf1;
	if (p2[0] == '/')
		p2 = create_path(p2, buf2, sizeof(buf2));
	memset(&m, 0, sizeof(m));
	m.m_lc_vfs_link.len1 = strlen(p1) + 1;
	m.m_lc_vfs_link.len2 = strlen(p2) + 1;
	m.m_lc_vfs_link.name1 = (vir_bytes) p1;
	m.m_lc_vfs_link.name2 = (vir_bytes) p2;
	return vfs_at2(call, &m, call == VFS_SYMLINK ? at_dir(fd2, p2) :
	    at_dir(fd1, p1), call == VFS_SYMLINK ? FBSD_AT_FDCWD :
	    at_dir(fd2, p2), flags, &f->result);
}

/* link(const char *path, const char *to) */
int
sys_link(struct shim_frame *f)
{
	return two_paths(f, VFS_LINK, (const char *) f->rdi, FBSD_AT_FDCWD,
	    (const char *) f->rsi, FBSD_AT_FDCWD, 0);
}

/* linkat(int fd1, const char *path1, int fd2, const char *path2, int flag) */
int
sys_linkat(struct shim_frame *f)
{
	if (f->r8 & ~(uint64_t) FBSD_AT_SYMLINK_FOLLOW)
		return FBSD_EINVAL;
	return two_paths(f, VFS_LINK, (const char *) f->rsi, (int) f->rdi,
	    (const char *) f->r10, (int) f->rdx, (int) f->r8);
}

/* symlink(const char *path, const char *link) */
int
sys_symlink(struct shim_frame *f)
{
	return two_paths(f, VFS_SYMLINK, (const char *) f->rdi, FBSD_AT_FDCWD,
	    (const char *) f->rsi, FBSD_AT_FDCWD, 0);
}

/* symlinkat(const char *path1, int fd, const char *path2) */
int
sys_symlinkat(struct shim_frame *f)
{
	return two_paths(f, VFS_SYMLINK, (const char *) f->rdi, FBSD_AT_FDCWD,
	    (const char *) f->rdx, (int) f->rsi, 0);
}

/* rename(const char *from, const char *to) */
int
sys_rename(struct shim_frame *f)
{
	return two_paths(f, VFS_RENAME, (const char *) f->rdi, FBSD_AT_FDCWD,
	    (const char *) f->rsi, FBSD_AT_FDCWD, 0);
}

/* renameat(int fromfd, const char *from, int tofd, const char *to) */
int
sys_renameat(struct shim_frame *f)
{
	return two_paths(f, VFS_RENAME, (const char *) f->rsi, (int) f->rdi,
	    (const char *) f->r10, (int) f->rdx, 0);
}

/* rmdir(const char *path) */
int
sys_rmdir(struct shim_frame *f)
{
	return path_only(f, VFS_RMDIR, (const char *) f->rdi, FBSD_AT_FDCWD,
	    0, 0);
}

/* fchmodat(int fd, const char *path, mode_t mode, int flag). VFS follows
 * symbolic links; with AT_SYMLINK_NOFOLLOW the mode of a link cannot
 * change (EOPNOTSUPP), as on FreeBSD file systems without lchmod.
 */
static int
chmod_at(struct shim_frame *f, int dirfd, const char *path, int mode,
	int flags)
{
	struct shim_frame sf;
	struct fbsd_stat st;
	int r;

	if (flags & ~FBSD_AT_SYMLINK_NOFOLLOW)
		return FBSD_EINVAL;
	if (flags & FBSD_AT_SYMLINK_NOFOLLOW) {
		sf = *f;
		sf.rdi = (uint64_t) dirfd;
		sf.rsi = (uint64_t) path;
		sf.rdx = (uint64_t) &st;
		sf.r10 = FBSD_AT_SYMLINK_NOFOLLOW;
		if ((r = sys_fstatat(&sf)) != 0)
			return r;
		if ((st.st_mode & 0170000) == 0120000)
			return FBSD_EOPNOTSUPP;
	}
	return path_only(f, VFS_CHMOD, path, at_dir(dirfd, path), 0, mode);
}

/* chmod(const char *path, mode_t mode) */
int
sys_chmod(struct shim_frame *f)
{
	return chmod_at(f, FBSD_AT_FDCWD, (const char *) f->rdi, (int) f->rsi,
	    0);
}

int
sys_fchmodat(struct shim_frame *f)
{
	return chmod_at(f, (int) f->rdi, (const char *) f->rsi, (int) f->rdx,
	    (int) f->r10);
}

/* fchmod(int fd, mode_t mode) */
int
sys_fchmod(struct shim_frame *f)
{
	message m;

	memset(&m, 0, sizeof(m));
	m.m_lc_vfs_fchmod.fd = (int) f->rdi;
	m.m_lc_vfs_fchmod.mode = (mode_t) f->rsi;
	return shim_call(VFS_PROC_NR, VFS_FCHMOD, &m, &f->result);
}

/* fchownat(int fd, const char *path, uid_t owner, gid_t group, int flag).
 * VFS follows symbolic links: lchown of a link, and fchownat of a link
 * with AT_SYMLINK_NOFOLLOW, change nothing.
 */
static void
fill_chown(message *m, const char *path, void *arg)
{
	(void) arg;
	m->m_lc_vfs_chown.len = strlen(path) + 1;
	m->m_lc_vfs_chown.name = (vir_bytes) path;
}

static int
chown_at(struct shim_frame *f, int dirfd, const char *path, uint32_t owner,
	uint32_t group, int flags)
{
	struct shim_frame sf;
	struct fbsd_stat st;
	message m;
	int r;

	if (flags & ~FBSD_AT_SYMLINK_NOFOLLOW)
		return FBSD_EINVAL;
	if (flags & FBSD_AT_SYMLINK_NOFOLLOW) {
		sf = *f;
		sf.rdi = (uint64_t) dirfd;
		sf.rsi = (uint64_t) path;
		sf.rdx = (uint64_t) &st;
		sf.r10 = FBSD_AT_SYMLINK_NOFOLLOW;
		if ((r = sys_fstatat(&sf)) != 0)
			return r;
		if ((st.st_mode & 0170000) == 0120000) {
			f->result = 0;
			return 0;
		}
	}
	memset(&m, 0, sizeof(m));
	m.m_lc_vfs_chown.owner = owner;
	m.m_lc_vfs_chown.group = group;
	return path_call(VFS_CHOWN, path, dirfd, 0, PATH_COMPAT, fill_chown,
	    NULL, &m, &f->result);
}

int
sys_chown(struct shim_frame *f)
{
	return chown_at(f, FBSD_AT_FDCWD, (const char *) f->rdi,
	    (uint32_t) f->rsi, (uint32_t) f->rdx, 0);
}

int
sys_lchown(struct shim_frame *f)
{
	return chown_at(f, FBSD_AT_FDCWD, (const char *) f->rdi,
	    (uint32_t) f->rsi, (uint32_t) f->rdx, FBSD_AT_SYMLINK_NOFOLLOW);
}

int
sys_fchownat(struct shim_frame *f)
{
	return chown_at(f, (int) f->rdi, (const char *) f->rsi,
	    (uint32_t) f->rdx, (uint32_t) f->r10, (int) f->r8);
}

/* fchown(int fd, uid_t owner, gid_t group) */
int
sys_fchown(struct shim_frame *f)
{
	message m;

	memset(&m, 0, sizeof(m));
	m.m_lc_vfs_chown.fd = (int) f->rdi;
	m.m_lc_vfs_chown.owner = (uint32_t) f->rsi;
	m.m_lc_vfs_chown.group = (uint32_t) f->rdx;
	return shim_call(VFS_PROC_NR, VFS_FCHOWN, &m, &f->result);
}

/* truncate(const char *path, off_t length) */
int
sys_truncate(struct shim_frame *f)
{
	const char *path = (const char *) f->rdi;
	struct stat st;
	message m;
	int r;

	memset(&m, 0, sizeof(m));
	m.m_lc_vfs_truncate.name = (vir_bytes) path;
	m.m_lc_vfs_truncate.len = strlen(path) + 1;
	m.m_lc_vfs_truncate.offset = (off_t) f->rsi;
	r = shim_call(VFS_PROC_NR, VFS_TRUNCATE, &m, &f->result);
	/* FreeBSD gives EISDIR for a directory, MINIX EINVAL. */
	if (r == FBSD_EINVAL && shim_stat(path, &st) == 0 &&
	    S_ISDIR(st.st_mode))
		return FBSD_EISDIR;
	return r;
}

/* ftruncate(int fd, off_t length) */
int
sys_ftruncate(struct shim_frame *f)
{
	message m;
	uint64_t res;
	int r;

	memset(&m, 0, sizeof(m));
	m.m_lc_vfs_truncate.fd = (int) f->rdi;
	m.m_lc_vfs_truncate.offset = (off_t) f->rsi;
	r = shim_call(VFS_PROC_NR, VFS_FTRUNCATE, &m, &f->result);
	/* FreeBSD gives EINVAL for a descriptor that is open only for
	 * reading, MINIX EBADF.
	 */
	if (r == FBSD_EBADF && vfs_fcntl((int) f->rdi, F_GETFD, 0, 0,
	    &res) == 0)
		return FBSD_EINVAL;
	return r;
}

/* fsync(int fd) and fdatasync(int fd) */
int
sys_fsync(struct shim_frame *f)
{
	struct stat st;
	message m;

	/* FreeBSD gives EINVAL for a pipe or a socket. */
	if (shim_fstat((int) f->rdi, &st) == 0 &&
	    (S_ISFIFO(st.st_mode) || S_ISSOCK(st.st_mode)))
		return FBSD_EINVAL;
	memset(&m, 0, sizeof(m));
	m.m_lc_vfs_fsync.fd = (int) f->rdi;
	return shim_call(VFS_PROC_NR, VFS_FSYNC, &m, &f->result);
}

/* sync(void) */
int
sys_sync(struct shim_frame *f)
{
	message m;

	memset(&m, 0, sizeof(m));
	return shim_call(VFS_PROC_NR, VFS_SYNC, &m, &f->result);
}

/* The times of utimensat and futimens. UTIME_NOW and UTIME_OMIT have other
 * values on FreeBSD.
 */
#define FBSD_UTIME_NOW	(-1L)
#define FBSD_UTIME_OMIT	(-2L)

static long
utime_nsec(long nsec)
{
	if (nsec == FBSD_UTIME_NOW)
		return UTIME_NOW;
	if (nsec == FBSD_UTIME_OMIT)
		return UTIME_OMIT;
	return nsec;
}

static void
fill_utimens(message *m, const char *path, void *arg)
{
	(void) arg;
	m->m_vfs_utimens.len = strlen(path) + 1;
	m->m_vfs_utimens.name = (char *) path;
}

/* The times of a file. As for open, the lookup of an absolute path is in
 * FBSD_ROOT first.
 */
static int
set_times(struct shim_frame *f, int fd, int dirfd, const char *path,
	const int64_t *tv, int flags)
{
	message m;

	if (flags & ~FBSD_AT_SYMLINK_NOFOLLOW)
		return FBSD_EINVAL;
	memset(&m, 0, sizeof(m));
	if (tv == NULL) {
		m.m_vfs_utimens.ansec = UTIME_NOW;
		m.m_vfs_utimens.mnsec = UTIME_NOW;
	} else {
		m.m_vfs_utimens.atime = tv[0];
		m.m_vfs_utimens.ansec = utime_nsec(tv[1]);
		m.m_vfs_utimens.mtime = tv[2];
		m.m_vfs_utimens.mnsec = utime_nsec(tv[3]);
	}
	m.m_vfs_utimens.flags = flags;
	if (path == NULL) {
		m.m_vfs_utimens.fd = fd;
		return shim_call(VFS_PROC_NR, VFS_UTIMENS, &m, &f->result);
	}
	if (path[0] == '\0')
		return FBSD_ENOENT;
	return path_call(VFS_UTIMENS, path, dirfd, 0, PATH_COMPAT, fill_utimens,
	    NULL, &m, &f->result);
}

/* futimens(int fd, const struct timespec times[2]) */
int
sys_futimens(struct shim_frame *f)
{
	return set_times(f, (int) f->rdi, FBSD_AT_FDCWD, NULL,
	    (const int64_t *) f->rsi, 0);
}

/* utimensat(int fd, const char *path, const struct timespec times[2],
 * int flag)
 */
int
sys_utimensat(struct shim_frame *f)
{
	return set_times(f, -1, (int) f->rdi, (const char *) f->rsi,
	    (const int64_t *) f->rdx, (int) f->r10);
}

/* utimes(const char *path, const struct timeval *tv), and lutimes and
 * futimes: microseconds to nanoseconds.
 */
static int
utimes_tv(struct shim_frame *f, int fd, const char *path,
	const int64_t *tv, int flags)
{
	int64_t ts[4];

	if (tv == NULL)
		return set_times(f, fd, FBSD_AT_FDCWD, path, NULL, flags);
	ts[0] = tv[0];
	ts[1] = tv[1] * 1000;
	ts[2] = tv[2];
	ts[3] = tv[3] * 1000;
	return set_times(f, fd, FBSD_AT_FDCWD, path, ts, flags);
}

int
sys_utimes(struct shim_frame *f)
{
	return utimes_tv(f, -1, (const char *) f->rdi,
	    (const int64_t *) f->rsi, 0);
}

int
sys_lutimes(struct shim_frame *f)
{
	return utimes_tv(f, -1, (const char *) f->rdi,
	    (const int64_t *) f->rsi, FBSD_AT_SYMLINK_NOFOLLOW);
}

int
sys_futimes(struct shim_frame *f)
{
	return utimes_tv(f, (int) f->rdi, NULL, (const int64_t *) f->rsi, 0);
}

/* struct statfs of FreeBSD 12 and later. */
struct fbsd_statfs {
	uint32_t f_version;
	uint32_t f_type;
	uint64_t f_flags;
	uint64_t f_bsize;
	uint64_t f_iosize;
	uint64_t f_blocks;
	uint64_t f_bfree;
	int64_t f_bavail;
	uint64_t f_files;
	int64_t f_ffree;
	uint64_t f_syncwrites;
	uint64_t f_asyncwrites;
	uint64_t f_syncreads;
	uint64_t f_asyncreads;
	uint32_t f_nvnodelistsize;
	uint32_t f_spare0;
	uint64_t f_spare[9];
	uint32_t f_namemax;
	uint32_t f_owner;
	int32_t f_fsid[2];
	char f_charspare[80];
	char f_fstypename[16];
	char f_mntfromname[1024];
	char f_mntonname[1024];
};

typedef char check_statfs[sizeof(struct fbsd_statfs) == 2344 ? 1 : -1];

#define FBSD_STATFS_VERSION	0x20140518
/* The mount flags with the same values on MINIX and FreeBSD: RDONLY,
 * SYNCHRONOUS, NOEXEC, NOSUID, NODEV, ASYNC.
 */
#define FBSD_MNT_SAME		0x5f

static void
copy_name(char *to, size_t size, const char *from)
{
	size_t i;

	for (i = 0; i + 1 < size && from[i] != '\0'; i++)
		to[i] = from[i];
	memset(to + i, 0, size - i);
}

static void
statfs_out(const struct statvfs *sv, struct fbsd_statfs *sf)
{
	memset(sf, 0, sizeof(*sf));
	sf->f_version = FBSD_STATFS_VERSION;
	sf->f_flags = sv->f_flag & FBSD_MNT_SAME;
	sf->f_bsize = sv->f_frsize;
	sf->f_iosize = sv->f_iosize;
	sf->f_blocks = sv->f_blocks;
	sf->f_bfree = sv->f_bfree;
	sf->f_bavail = (int64_t) sv->f_bavail;
	sf->f_files = sv->f_files;
	sf->f_ffree = (int64_t) sv->f_favail;
	sf->f_syncwrites = sv->f_syncwrites;
	sf->f_asyncwrites = sv->f_asyncwrites;
	sf->f_syncreads = sv->f_syncreads;
	sf->f_asyncreads = sv->f_asyncreads;
	sf->f_namemax = (uint32_t) sv->f_namemax;
	sf->f_owner = sv->f_owner;
	sf->f_fsid[0] = sv->f_fsidx.__fsid_val[0];
	sf->f_fsid[1] = sv->f_fsidx.__fsid_val[1];
	copy_name(sf->f_fstypename, sizeof(sf->f_fstypename),
	    sv->f_fstypename);
	copy_name(sf->f_mntfromname, sizeof(sf->f_mntfromname),
	    sv->f_mntfromname);
	copy_name(sf->f_mntonname, sizeof(sf->f_mntonname), sv->f_mntonname);
}

static int
statfs_call(struct shim_frame *f, int fd, const char *path,
	struct fbsd_statfs *sf)
{
	struct statvfs sv;
	message m;
	int r;

	memset(&m, 0, sizeof(m));
	m.m_lc_vfs_statvfs1.buf = (vir_bytes) &sv;
	m.m_lc_vfs_statvfs1.flags = ST_WAIT;
	if (path != NULL) {
		m.m_lc_vfs_statvfs1.len = strlen(path) + 1;
		m.m_lc_vfs_statvfs1.name = (vir_bytes) path;
		r = shim_call(VFS_PROC_NR, VFS_STATVFS1, &m, &f->result);
	} else {
		m.m_lc_vfs_statvfs1.fd = fd;
		r = shim_call(VFS_PROC_NR, VFS_FSTATVFS1, &m, &f->result);
	}
	if (r != 0)
		return r;
	statfs_out(&sv, sf);
	f->result = 0;
	return 0;
}

/* statfs(const char *path, struct statfs *buf). An absolute path is first
 * looked up in FBSD_ROOT, as in path_call().
 */
int
sys_statfs(struct shim_frame *f)
{
	const char *path = (const char *) f->rdi;
	char buf[PATH_MAX];
	size_t rlen = sizeof(FBSD_ROOT) - 1, plen;
	int r;

	if (path[0] == '/' && path[1] != '\0' &&
	    rlen + (plen = strlen(path)) < sizeof(buf)) {
		memcpy(buf, FBSD_ROOT, rlen);
		memcpy(buf + rlen, path, plen + 1);
		r = statfs_call(f, -1, buf, (struct fbsd_statfs *) f->rsi);
		if (r != FBSD_ENOENT && r != FBSD_ENOTDIR)
			return r;
		if (compat_resolve(buf, sizeof(buf), 1) &&
		    (r = statfs_call(f, -1, buf, (struct fbsd_statfs *) f->rsi))
		    != FBSD_ENOENT && r != FBSD_ENOTDIR)
			return r;
	}
	return statfs_call(f, -1, path, (struct fbsd_statfs *) f->rsi);
}

/* fstatfs(int fd, struct statfs *buf) */
int
sys_fstatfs(struct shim_frame *f)
{
	return statfs_call(f, (int) f->rdi, NULL,
	    (struct fbsd_statfs *) f->rsi);
}

/* getfsstat(struct statfs *buf, long bufsize, int mode). The mode values
 * MNT_WAIT and MNT_NOWAIT are the same as ST_WAIT and ST_NOWAIT; FreeBSD
 * gives EINVAL for other modes. The MINIX
 * entries go into memory of mmap: a struct statvfs is large.
 */
int
sys_getfsstat(struct shim_frame *f)
{
	struct fbsd_statfs *out = (struct fbsd_statfs *) f->rdi;
	int64_t bufsize = (int64_t) f->rsi;
	struct shim_frame mf;
	struct statvfs *sv;
	message m;
	uint64_t count, size, want, i;
	int r;

	if (bufsize < 0 || (f->rdx != ST_WAIT && f->rdx != ST_NOWAIT))
		return FBSD_EINVAL;
	memset(&m, 0, sizeof(m));
	m.m_lc_vfs_getvfsstat.flags = (int) f->rdx;
	if ((r = shim_call(VFS_PROC_NR, VFS_GETVFSSTAT, &m, &count)) != 0)
		return r;
	want = out == NULL ? 0 : (uint64_t) bufsize / sizeof(*out);
	if (want == 0 || count == 0) {
		f->result = count;
		return 0;
	}
	if (want > count)
		want = count;
	size = want * sizeof(*sv);
	memset(&mf, 0, sizeof(mf));
	mf.rsi = size;
	mf.rdx = PROT_READ | PROT_WRITE;
	mf.r10 = 0x1000 | 0x0002;		/* MAP_ANON | MAP_PRIVATE */
	mf.r8 = (uint64_t) -1;
	if ((r = sys_mmap(&mf)) != 0)
		return r;
	sv = (struct statvfs *) mf.result;
	memset(&m, 0, sizeof(m));
	m.m_lc_vfs_getvfsstat.buf = (vir_bytes) sv;
	m.m_lc_vfs_getvfsstat.len = size;
	m.m_lc_vfs_getvfsstat.flags = (int) f->rdx;
	if ((r = shim_call(VFS_PROC_NR, VFS_GETVFSSTAT, &m, &count)) == 0) {
		if (count > want)
			count = want;
		for (i = 0; i < count; i++)
			statfs_out(&sv[i], &out[i]);
		f->result = count;
	}
	memset(&mf, 0, sizeof(mf));
	mf.rdi = (uint64_t) sv;
	mf.rsi = size;
	(void) sys_munmap(&mf);
	return r;
}

/* copy_file_range(int infd, off_t *inoffp, int outfd, off_t *outoffp,
 * size_t len, unsigned int flags): read and write through a buffer. A
 * NULL offset pointer uses and moves the file offset.
 */
int
sys_copy_file_range(struct shim_frame *f)
{
	int64_t *inoff = (int64_t *) f->rsi, *outoff = (int64_t *) f->r10;
	uint64_t len = f->r8, total = 0, want;
	struct shim_frame rf, wf;
	char buf[RWV_BUF];
	int r;

	if (f->r9 != 0)
		return FBSD_EINVAL;
	while (total < len) {
		want = len - total < sizeof(buf) ? len - total : sizeof(buf);
		rf = *f;
		rf.rdi = f->rdi;
		rf.rsi = (uint64_t) buf;
		rf.rdx = want;
		rf.r10 = inoff != NULL ? (uint64_t) *inoff : 0;
		if ((r = rw(&rf, VFS_READ, inoff != NULL)) != 0) {
			if (total > 0)
				break;
			return r;
		}
		if (rf.result == 0)
			break;
		wf = *f;
		wf.rdi = f->rdx;
		wf.rsi = (uint64_t) buf;
		wf.rdx = rf.result;
		wf.r10 = outoff != NULL ? (uint64_t) *outoff : 0;
		if ((r = rw(&wf, VFS_WRITE, outoff != NULL)) != 0) {
			if (total > 0)
				break;
			return r;
		}
		if (inoff != NULL)
			*inoff += (int64_t) wf.result;
		if (outoff != NULL)
			*outoff += (int64_t) wf.result;
		total += wf.result;
		if (wf.result < rf.result)
			break;
	}
	f->result = total;
	return 0;
}

/* struct sf_hdtr of FreeBSD. */
struct fbsd_sf_hdtr {
	uint64_t headers;	/* struct iovec * */
	int32_t hdr_cnt;
	uint64_t trailers;	/* struct iovec * */
	int32_t trl_cnt;
};

/* Write the 'cnt' entries of the iovec array 'iov' to socket 's'. Add the
 * number of bytes to '*sent'.
 */
static int
send_iov(int s, uint64_t iov, int cnt, uint64_t *sent)
{
	struct shim_frame wf;
	int r;

	if (iov == 0 || cnt <= 0)
		return 0;
	memset(&wf, 0, sizeof(wf));
	wf.rdi = (uint64_t) s;
	wf.rsi = iov;
	wf.rdx = (uint64_t) cnt;
	if ((r = sys_writev(&wf)) != 0)
		return r;
	*sent += wf.result;
	return 0;
}

/* sendfile(int fd, int s, off_t offset, size_t nbytes,
 * struct sf_hdtr *hdtr, off_t *sbytes, int flags): the headers, then
 * 'nbytes' bytes of file 'fd' from 'offset' (to the end of the file if
 * 'nbytes' is 0), then the trailers, to the stream socket 's'. The shim
 * reads and writes through a buffer; the offset of 'fd' does not change.
 * The flags (SF_NODISKIO and others) have no effect. If the socket does
 * not block and is full, the call gives EAGAIN, with the number of bytes
 * sent in '*sbytes'.
 */
int
sys_sendfile(struct shim_frame *f)
{
	int fd = (int) f->rdi, s = (int) f->rsi;
	int64_t offset = (int64_t) f->rdx;
	uint64_t nbytes = f->r10, sent = 0, want;
	const struct fbsd_sf_hdtr *hdtr = (const struct fbsd_sf_hdtr *) f->r8;
	int64_t *sbytes = (int64_t *) f->r9;
	struct shim_frame rf, wf;
	char buf[RWV_BUF];
	int type = 0, r;
	uint32_t len = sizeof(type);

	memset(&rf, 0, sizeof(rf));
	rf.rdi = (uint64_t) s;
	rf.rsi = 0xffff;			/* SOL_SOCKET */
	rf.rdx = 0x1008;			/* SO_TYPE */
	rf.r10 = (uint64_t) &type;
	rf.r8 = (uint64_t) &len;
	if ((r = sys_getsockopt(&rf)) != 0)
		return r;
	if (type != 1 || offset < 0)		/* SOCK_STREAM */
		return FBSD_EINVAL;
	memset(&rf, 0, sizeof(rf));		/* ENOTCONN if not connected */
	len = sizeof(buf);
	rf.rdi = (uint64_t) s;
	rf.rsi = (uint64_t) buf;
	rf.rdx = (uint64_t) &len;
	if ((r = sys_getpeername(&rf)) != 0)
		return r;
	if (hdtr != NULL)
		r = send_iov(s, hdtr->headers, hdtr->hdr_cnt, &sent);
	while (r == 0 && (nbytes == 0 || (uint64_t) offset <
	    (uint64_t) f->rdx + nbytes)) {
		want = sizeof(buf);
		if (nbytes != 0 && (uint64_t) f->rdx + nbytes - offset < want)
			want = (uint64_t) f->rdx + nbytes - offset;
		memset(&rf, 0, sizeof(rf));
		rf.rdi = (uint64_t) fd;
		rf.rsi = (uint64_t) buf;
		rf.rdx = want;
		rf.r10 = (uint64_t) offset;
		if ((r = rw(&rf, VFS_READ, 1)) != 0 || rf.result == 0)
			break;
		memset(&wf, 0, sizeof(wf));
		wf.rdi = (uint64_t) s;
		wf.rsi = (uint64_t) buf;
		wf.rdx = rf.result;
		if ((r = rw(&wf, VFS_WRITE, 0)) != 0)
			break;
		offset += (int64_t) wf.result;
		sent += wf.result;
		if (wf.result < rf.result)
			r = FBSD_EAGAIN;
	}
	if (r == 0 && hdtr != NULL)
		r = send_iov(s, hdtr->trailers, hdtr->trl_cnt, &sent);
	if (sbytes != NULL)
		*sbytes = (int64_t) sent;
	f->result = 0;
	return r;
}

static void
fill_mknod(message *m, const char *path, void *arg)
{
	(void) arg;
	m->m_lc_vfs_mknod.len = strlen(path) + 1;
	m->m_lc_vfs_mknod.name = (vir_bytes) path;
}

/* mknodat(int fd, const char *path, mode_t mode, dev_t dev). The mode bits
 * of the file types are the same.
 */
int
sys_mknodat(struct shim_frame *f)
{
	message m;

	memset(&m, 0, sizeof(m));
	m.m_lc_vfs_mknod.mode = (mode_t) f->rdx;
	m.m_lc_vfs_mknod.device = (dev_t) f->r10;
	return path_call(VFS_MKNOD, (const char *) f->rsi, (int) f->rdi, 0,
	    PATH_CREATE, fill_mknod, NULL, &m, &f->result);
}

/* mkfifoat(int fd, const char *path, mode_t mode) */
int
sys_mkfifoat(struct shim_frame *f)
{
	message m;

	memset(&m, 0, sizeof(m));
	m.m_lc_vfs_mknod.mode = (mode_t) ((f->rdx & ~(uint64_t) S_IFMT) |
	    S_IFIFO);
	return path_call(VFS_MKNOD, (const char *) f->rsi, (int) f->rdi, 0,
	    PATH_CREATE, fill_mknod, NULL, &m, &f->result);
}

/* mkfifo(const char *path, mode_t mode) */
int
sys_mkfifo(struct shim_frame *f)
{
	f->rdx = f->rsi;
	f->rsi = f->rdi;
	f->rdi = (uint64_t) FBSD_AT_FDCWD;
	return sys_mkfifoat(f);
}

/* chroot(const char *path) */
int
sys_chroot(struct shim_frame *f)
{
	return path_only(f, VFS_CHROOT, (const char *) f->rdi, FBSD_AT_FDCWD,
	    0, 0);
}

/* funlinkat(int dfd, const char *path, int fd, int flag): unlinkat. The
 * check that 'path' is the file of 'fd' is not done.
 */
int
sys_funlinkat(struct shim_frame *f)
{
	f->rdx = f->r10;
	return sys_unlinkat(f);
}

#define FBSD_LOCK_SH		0x01
#define FBSD_LOCK_EX		0x02
#define FBSD_LOCK_NB		0x04
#define FBSD_LOCK_UN		0x08

/* flock(int fd, int how), with a lock of the whole file, as in the MINIX
 * libc. The open mode of the descriptor does not limit the type of lock.
 */
int
sys_flock(struct shim_frame *f)
{
	struct flock lck;
	uint64_t how = f->rsi;

	memset(&lck, 0, sizeof(lck));
	switch (how & ~(uint64_t) FBSD_LOCK_NB) {
	case FBSD_LOCK_SH:	lck.l_type = F_RDLCK; break;
	case FBSD_LOCK_EX:	lck.l_type = F_WRLCK; break;
	case FBSD_LOCK_UN:	lck.l_type = F_UNLCK; break;
	default:		return FBSD_EINVAL;
	}
	lck.l_whence = SEEK_SET;
	return vfs_fcntl((int) f->rdi, (how & FBSD_LOCK_NB) ? F_FLOCK_SETLK :
	    F_FLOCK_SETLKW, 0, (uint64_t) &lck, &f->result);
}

#define FBSD_CLOSE_RANGE_CLOEXEC	(1 << 2)

/* close_range(u_int lowfd, u_int highfd, int flags) */
int
sys_close_range(struct shim_frame *f)
{
	struct shim_frame cf;
	uint64_t res;
	unsigned int fd, high = (unsigned int) f->rsi;

	if (f->rdx & ~(uint64_t) FBSD_CLOSE_RANGE_CLOEXEC ||
	    (unsigned int) f->rdi > high)
		return FBSD_EINVAL;
	if (high >= OPEN_MAX)
		high = OPEN_MAX - 1;
	for (fd = (unsigned int) f->rdi; fd <= high; fd++) {
		if (f->rdx & FBSD_CLOSE_RANGE_CLOEXEC) {
			(void) vfs_fcntl((int) fd, F_SETFD, FD_CLOEXEC, 0,
			    &res);
		} else {
			memset(&cf, 0, sizeof(cf));
			cf.rdi = fd;
			(void) sys_close(&cf);
		}
	}
	f->result = 0;
	return 0;
}

/* posix_fallocate(int fd, off_t offset, off_t len): the file grows to
 * offset + len, without a reservation of blocks. The call returns the error
 * as its value.
 */
int
sys_posix_fallocate(struct shim_frame *f)
{
	struct shim_frame tf;
	struct stat st;
	int64_t off = (int64_t) f->rsi, len = (int64_t) f->rdx;
	uint64_t fl;
	int r = 0;

	if (off < 0 || len <= 0)
		r = FBSD_EINVAL;
	else if (off + len < off)
		r = 27;				/* EFBIG */
	else if (vfs_fcntl((int) f->rdi, F_GETFL, 0, 0, &fl) != 0 ||
	    shim_fstat((int) f->rdi, &st) != 0 || (fl & O_ACCMODE) == O_RDONLY)
		r = FBSD_EBADF;
	else if (S_ISFIFO(st.st_mode) || S_ISSOCK(st.st_mode))
		r = 29;				/* ESPIPE */
	else if (!S_ISREG(st.st_mode))
		r = 19;				/* ENODEV */
	else if (off + len > st.st_size) {
		memset(&tf, 0, sizeof(tf));
		tf.rdi = f->rdi;
		tf.rsi = (uint64_t) (off + len);
		r = sys_ftruncate(&tf);
	}
	f->result = (uint64_t) r;
	return 0;
}

/* Shared memory objects of shm_open2 are files in /dev/shm, as in the MINIX
 * libc. SHM_ANON makes a file with a unique name and removes the name.
 */
#define FBSD_SHM_ANON		((const char *) 1)
#define FBSD_SHM_ALLOW_SEALING	0x01
#define FBSD_SHM_GROW_ON_WRITE	0x02
#define SHM_DIR			"/dev/shm/"

static int
shm_path(const char *name, char *path, size_t size)
{
	size_t len;

	if (name[0] != '/' || name[1] == '\0')
		return FBSD_EINVAL;
	len = strlen(name + 1);
	if (len > NAME_MAX || sizeof(SHM_DIR) + len > size)
		return 63;			/* ENAMETOOLONG */
	memcpy(path, SHM_DIR, sizeof(SHM_DIR) - 1);
	memcpy(path + sizeof(SHM_DIR) - 1, name + 1, len + 1);
	for (len = sizeof(SHM_DIR) - 1; path[len] != '\0'; len++)
		if (path[len] == '/')
			return FBSD_EINVAL;
	return 0;
}

static size_t
put_dec(char *buf, uint64_t v)
{
	char tmp[20];
	size_t n = 0, i;

	do {
		tmp[n++] = (char) ('0' + v % 10);
		v /= 10;
	} while (v != 0);
	for (i = 0; i < n; i++)
		buf[i] = tmp[n - 1 - i];
	return n;
}

/* shm_open2(const char *path, int flags, mode_t mode, int shmflags,
 * const char *name)
 */
int
sys_shm_open2(struct shim_frame *f)
{
	static unsigned int counter;
	const char *name = (const char *) f->rdi;
	char path[PATH_MAX];
	struct shim_frame of, uf;
	size_t len;
	uint64_t pid;
	message m;
	int r, tries;

	if (f->r10 & ~(uint64_t) (FBSD_SHM_ALLOW_SEALING |
	    FBSD_SHM_GROW_ON_WRITE))
		return FBSD_EINVAL;
	memset(&of, 0, sizeof(of));
	of.rdi = (uint64_t) path;
	of.rdx = f->rdx;
	if (name != FBSD_SHM_ANON) {
		if ((r = shm_path(name, path, sizeof(path))) != 0)
			return r;
		of.rsi = f->rsi | FBSD_O_NOFOLLOW;
		if ((r = sys_open(&of)) != 0)
			return r;
		f->result = of.result;
		return 0;
	}
	memset(&m, 0, sizeof(m));
	if ((r = shim_call(PM_PROC_NR, PM_GETPID, &m, &pid)) != 0)
		return r;
	for (tries = 0; tries < 100; tries++) {
		len = sizeof(SHM_DIR) - 1;
		memcpy(path, SHM_DIR ".anon.", len + 6);
		len += 6;
		len += put_dec(path + len, pid);
		path[len++] = '.';
		len += put_dec(path + len, counter++);
		path[len] = '\0';
		of.rsi = (f->rsi & FBSD_O_CLOEXEC) | FBSD_O_RDWR |
		    FBSD_O_CREAT | FBSD_O_EXCL | FBSD_O_NOFOLLOW;
		of.rdx = 0600;
		if ((r = sys_open(&of)) == 0) {
			(void) path_only(&uf, VFS_UNLINK, path, FBSD_AT_FDCWD,
			    0, 0);
			/* A new anonymous object has no seals only with
			 * SHM_ALLOW_SEALING, as memfd_create(2).
			 */
			if ((f->r10 & FBSD_SHM_ALLOW_SEALING) &&
			    (r = vfs_fcntl((int) of.result, F_ALLOW_SEALING, 0,
			    0, &uf.result)) != 0) {
				memset(&uf, 0, sizeof(uf));
				uf.rdi = of.result;
				(void) sys_close(&uf);
				return r;
			}
			f->result = of.result;
			return 0;
		}
		if (r != 17)			/* EEXIST */
			return r;
	}
	return 17;
}

/* shm_unlink(const char *path) */
int
sys_shm_unlink(struct shim_frame *f)
{
	char path[PATH_MAX];
	int r;

	if ((r = shm_path((const char *) f->rdi, path, sizeof(path))) != 0)
		return r;
	return path_only(f, VFS_UNLINK, path, FBSD_AT_FDCWD, 0, 0);
}

/* The value of a pathconf variable for a file with the mode 'mode'. The
 * values are the fixed limits of <limits.h>, as in fpathconf(2) of the
 * MINIX libc. The FreeBSD names 1 to 9 are the POSIX names.
 */
static int
pathconf_value(uint64_t name, mode_t mode, uint64_t *result)
{
	int64_t v;

	switch (name) {
	case 1:  v = S_ISDIR(mode) ? 1 : LINK_MAX; break;	/* LINK_MAX */
	case 2:  v = MAX_CANON; break;
	case 3:  v = MAX_INPUT; break;
	case 4:  v = NAME_MAX; break;
	case 5:  v = PATH_MAX; break;
	case 6:  v = PIPE_BUF; break;
	case 7:  v = 1; break;				/* CHOWN_RESTRICTED */
	case 8:  v = 1; break;				/* NO_TRUNC */
	case 9:  v = 0xff; break;			/* _POSIX_VDISABLE */
	case 12: v = 64; break;				/* FILESIZEBITS */
	case 18: v = PATH_MAX; break;			/* SYMLINK_MAX */
	case 53: case 54: case 55:			/* ASYNC, PRIO, SYNC_IO */
	case 59: case 60: case 61: case 62: case 63: case 64: case 65:
	case 66: case 67: case 68: case 70:
		v = 0;		/* not supported: ACLs, attributes and more */
		break;
	default:
		return FBSD_EINVAL;
	}
	*result = (uint64_t) v;
	return 0;
}

/* pathconf(const char *path, int name) and lpathconf */
int
sys_pathconf(struct shim_frame *f)
{
	struct stat st;
	int r;

	if ((r = shim_stat((const char *) f->rdi, &st)) != 0)
		return r;
	return pathconf_value(f->rsi, st.st_mode, &f->result);
}

/* fpathconf(int fd, int name) */
int
sys_fpathconf(struct shim_frame *f)
{
	struct stat st;
	int r;

	if ((r = shim_fstat((int) f->rdi, &st)) != 0)
		return r;
	return pathconf_value(f->rsi, st.st_mode, &f->result);
}

/* __realpathat(int fd, const char *path, char *buf, size_t size,
 * int flags): ENOSYS makes the FreeBSD libc find the path itself.
 */
int
sys___realpathat(struct shim_frame *f)
{
	(void) f;
	return FBSD_ENOSYS;
}

static void
fill_inotify(message *m, const char *path, void *arg)
{
	(void) arg;
	m->m_lc_vfs_inotify.len = strlen(path) + 1;
	m->m_lc_vfs_inotify.name = (vir_bytes) path;
}

/* inotify_add_watch_at(int fd, int dfd, const char *path, uint32_t mask):
 * the IN_* values of FreeBSD are the values of MINIX-CS.
 */
int
sys_inotify_add_watch_at(struct shim_frame *f)
{
	message m;

	memset(&m, 0, sizeof(m));
	m.m_lc_vfs_inotify.op = INOTIFY_ADD_WATCH;
	m.m_lc_vfs_inotify.fd = (int) f->rdi;
	m.m_lc_vfs_inotify.mask = (uint32_t) f->r10;
	return path_call(VFS_INOTIFY, (const char *) f->rdx, (int) f->rsi, 0,
	    PATH_COMPAT, fill_inotify, NULL, &m, &f->result);
}

/* inotify_rm_watch(int fd, int wd) */
int
sys_inotify_rm_watch(struct shim_frame *f)
{
	message m;

	memset(&m, 0, sizeof(m));
	m.m_lc_vfs_inotify.op = INOTIFY_RM_WATCH;
	m.m_lc_vfs_inotify.fd = (int) f->rdi;
	m.m_lc_vfs_inotify.wd = (int) f->rsi;
	return shim_call(VFS_PROC_NR, VFS_INOTIFY, &m, &f->result);
}
