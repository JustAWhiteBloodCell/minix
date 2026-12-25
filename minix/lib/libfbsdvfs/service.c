/*
 * libfbsdvfs, the host part: the file server.
 *
 * The threads of the receive pool (docs/service-threads.md) receive the
 * requests of VFS, do them and reply. The kernel gives a request to the
 * thread on the CPU of the sender, thus the requests run at the same time on
 * all CPUs. The leader (the first thread) does the mount, the unmount and
 * the messages that are not requests of VFS. The thread that received the
 * request for a mount waits for the leader, and then replies: the kernel
 * gives a reply to the thread of VFS whose request the sender received. The
 * leader also sends a reply for which VFS did not wait at that moment.
 *
 * A file system on a disk has one mount, with the number 0. If the source of a
 * mount is a name (fs_named), the server can have FS_MAX_MOUNTS mounts, and VFS
 * gives them the numbers from 1.
 */
#include <minix/drivers.h>
#include <minix/bdev.h>
#include <minix/fsdriver.h>
#include <minix/vfsif.h>
#include <minix/vm.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#include <fbsdkpi/fbsdkpi.h>

#include "fbsdvfs_host.h"
#include "include/fbsdvfs.h"
#include "service.h"

/*
 * The threads of the pool. VFS has at most NR_WTHREADS (16) requests in
 * progress: with more threads than that, a request never waits for a thread.
 */
#define POOL_THREADS	17

__CTASSERT(FBSDVFS_MOUNTS == FS_MAX_MOUNTS + 1);
__CTASSERT(FBSDVFS_INO_BITS == FS_INO_BITS);

static const char *fs_type;		/* the type of the file system */
static int fs_named;			/* the source of a mount is a name */
static int lowmem;			/* vm_lowmem_notify() at the start */
static dev_t fs_dev;			/* the disk, if not fs_named */
static int nmounts;
static char is_mounted[FBSDVFS_MOUNTS];
static volatile int running;
static endpoint_t leader_ep;

/* The mount and the unmount exclude the other requests. */
static pthread_rwlock_t mount_lock = PTHREAD_RWLOCK_INITIALIZER;

/* The messages from the pool to the leader. */
enum msg_kind {
	MSG_OTHER,		/* no request of VFS */
	MSG_REQUEST,		/* a thread waits for the reply in 'm' */
	MSG_REPLY		/* a reply for VFS */
};
struct service_msg {
	struct service_msg	*next;
	message			 m;
	int			 status;
	enum msg_kind		 kind;
	int			 done;	/* the reply is in 'm' */
};
static pthread_mutex_t msg_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t msg_done = PTHREAD_COND_INITIALIZER;
static struct service_msg *msg_head, **msg_tail = &msg_head;
/* The requests that the leader did for the pool, whose reply is not sent. */
static int pool_replies;

/*
 * The mount points: the files on which other file systems are mounted. A
 * file is a mount point until VFS drops its last reference to it.
 */
static pthread_mutex_t mountpt_lock = PTHREAD_MUTEX_INITIALIZER;
static ino_t *mountpts;
static unsigned int nmountpts;

static int
mountpt_find(ino_t ino)
{
	unsigned int i;

	for (i = 0; i < nmountpts; i++)
		if (mountpts[i] == ino)
			return i;
	return -1;
}

static int
is_mountpt(ino_t ino)
{
	int found;

	pthread_mutex_lock(&mountpt_lock);
	found = mountpt_find(ino) >= 0;
	pthread_mutex_unlock(&mountpt_lock);
	return found;
}

static void
attr_node(const struct fbsdvfs_attr *attr, struct fsdriver_node *node)
{

	node->fn_ino_nr = attr->ino;
	node->fn_mode = attr->mode;
	node->fn_size = attr->size;
	node->fn_uid = attr->uid;
	node->fn_gid = attr->gid;
	node->fn_dev = S_ISBLK(attr->mode) || S_ISCHR(attr->mode) ?
	    (dev_t)attr->rdev : NO_DEV;
}

/*
 * The requests (struct fsdriver).
 */
static void
mount_done(unsigned int mnt, dev_t dev, const struct fbsdvfs_attr *attr,
    struct fsdriver_node *root, unsigned int *res_flags)
{

	mapcache_mount(mnt, dev);
	attr_node(attr, root);
	is_mounted[mnt] = TRUE;
	nmounts++;
	*res_flags = RES_THREADED | RES_DIRECT | RES_64BIT;
}

static int
fs_mount(dev_t dev, unsigned int flags, struct fsdriver_node *root,
    unsigned int *res_flags)
{
	struct fbsdvfs_attr attr;
	char name[32];
	int error, r, rdonly = (flags & REQ_RDONLY) != 0;

	if ((r = service_disk_open(dev, !rdonly)) != OK)
		return r;
	snprintf(name, sizeof(name), "disk %u/%u", major(dev), minor(dev));
	error = fbsdvfs_mount(0, fs_type, name, name, rdonly, &attr);
	if (error != 0) {
		service_disk_close();
		return service_error(error);
	}
	fs_dev = dev;
	mount_done(0, dev, &attr, root, res_flags);
	return OK;
}

/* The file system refuses a second mount of the same source. */
static int
fs_mmount(unsigned int mnt, const char *source, dev_t dev, unsigned int flags,
    struct fsdriver_node *root, unsigned int *res_flags)
{
	struct fbsdvfs_attr attr;
	int error;

	if (source[0] == '\0')
		return ENOTBLK;		/* a disk */
	error = fbsdvfs_mount(mnt, fs_type, NULL, source,
	    (flags & REQ_RDONLY) != 0, &attr);
	if (error != 0)
		return service_error(error);
	mount_done(mnt, dev, &attr, root, res_flags);
	return OK;
}

static void
fs_munmount(unsigned int mnt)
{
	unsigned int i, n = 0;
	int error;

	mapcache_sync(mnt);
	mapcache_unmount(mnt);
	if ((error = fbsdvfs_unmount(mnt)) != 0)
		printf("%s: the unmount gives error %d\n", fs_type, error);
	for (i = 0; i < nmountpts; i++)
		if (FS_INO_MOUNT(mountpts[i]) != mnt)
			mountpts[n++] = mountpts[i];
	nmountpts = n;
	is_mounted[mnt] = FALSE;
	nmounts--;
}

static void
fs_unmount(void)
{

	fs_munmount(0);
	service_disk_close();
}

static int
fs_lookup(ino_t dir, char *name, struct fsdriver_node *node, int *mountpt)
{
	struct fbsdvfs_attr attr;
	int error;

	if ((error = fbsdvfs_lookup(dir, name, &attr)) != 0)
		return service_error(error);
	attr_node(&attr, node);
	*mountpt = S_ISDIR(attr.mode) && is_mountpt(attr.ino);
	return OK;
}

static int
fs_putnode(ino_t ino, unsigned int count)
{
	unsigned int left;
	int error, i;

	if ((error = fbsdvfs_put(ino, count, &left)) != 0)
		return service_error(error);
	if (left == 0) {
		pthread_mutex_lock(&mountpt_lock);
		if ((i = mountpt_find(ino)) >= 0)
			mountpts[i] = mountpts[--nmountpts];
		pthread_mutex_unlock(&mountpt_lock);
	}
	return OK;
}

static int
fs_mountpt(ino_t ino)
{
	struct fbsdvfs_attr attr;
	ino_t *n;
	int error, r = OK;

	if ((error = fbsdvfs_getattr(ino, &attr)) != 0)
		return service_error(error);
	if (!S_ISDIR(attr.mode))
		return ENOTDIR;
	pthread_mutex_lock(&mountpt_lock);
	if (mountpt_find(ino) >= 0)
		r = EBUSY;
	else if ((n = realloc(mountpts, (nmountpts + 1) * sizeof(*n))) ==
	    NULL)
		r = ENOMEM;
	else {
		mountpts = n;
		mountpts[nmountpts++] = ino;
	}
	pthread_mutex_unlock(&mountpt_lock);
	return r;
}

/* A read or write gives a number of bytes, or -E for the FreeBSD error E. */
static ssize_t
io_result(long r)
{

	return r >= 0 ? r : service_error((int)-r);
}

static ssize_t
fs_read(ino_t ino, struct fsdriver_data *data, size_t bytes, off_t pos,
    int call __unused)
{

	mapcache_read(ino, pos, bytes);
	return io_result(fbsdvfs_read(ino, data, bytes, pos));
}

static ssize_t
fs_write(ino_t ino, struct fsdriver_data *data, size_t bytes, off_t pos,
    int call __unused)
{

	return io_result(mapcache_write(ino, data, bytes, pos));
}

static ssize_t
fs_peek(ino_t ino, struct fsdriver_data *data __unused, size_t bytes,
    off_t pos, int call __unused)
{

	return mapcache_peek(ino, bytes, pos);
}

static ssize_t
fs_poke(ino_t ino, struct fsdriver_data *data __unused, size_t bytes,
    off_t pos, int call __unused)
{

	return mapcache_poke(ino, bytes, pos);
}

static ssize_t
fs_bread(dev_t dev, struct fsdriver_data *data, size_t bytes, off_t pos,
    int call)
{

	if (dev != fs_dev)
		return service_dev_raw(dev, data, bytes, pos, call == FSC_WRITE);
	return service_disk_raw(data, bytes, pos, call == FSC_WRITE);
}

/*
 * Give VM a part of a block device, for a mapping of the device: the disk of
 * this file system, or an unmounted device when this is the root file system.
 * VM uses the pages one time only: the next mapping reads the device again.
 * The part of the last page after the end of the device is zero. A page after
 * the end of the device gives 0 bytes: VM does not map it.
 */
static ssize_t
fs_bpeek(dev_t dev, struct fsdriver_data *unused __unused, size_t bytes,
    off_t pos, int call __unused)
{
	static u32_t flags;
	struct fsdriver_data data;
	char *buf;
	ssize_t r;

	buf = mmap(NULL, bytes, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE,
	    -1, 0);
	if (buf == MAP_FAILED)
		return ENOMEM;
	data.endpt = SELF;
	data.ptr = buf;
	data.size = bytes;
	if (dev != fs_dev)
		r = service_dev_raw(dev, &data, bytes, pos, FALSE);
	else
		r = service_disk_raw(&data, bytes, pos, FALSE);
	if (r > 0) {
		/* VM takes only pages that have memory: write to all. */
		memset(buf + r, 0, bytes - r);
		r = vm_set_cacheblock(buf, dev, pos, VMC_NO_INODE, 0, &flags,
		    bytes, VMSF_ONCE);
		if (r == OK)
			r = bytes;
	}
	(void)munmap(buf, bytes);
	return r;
}

/* The state of a directory read. */
struct dents {
	struct fsdriver_dentry	entry;
	ssize_t			result;
};

static int
dents_add(void *arg, unsigned long long ino, const char *name,
    unsigned int namelen, unsigned int type)
{
	struct dents *d = arg;

	d->result = fsdriver_dentry_add(&d->entry, ino, name, namelen, type);
	return d->result > 0;
}

static ssize_t
fs_getdents(ino_t ino, struct fsdriver_data *data, size_t bytes, off_t *pos)
{
	struct dents d;
	char buf[4096] __aligned(8);
	long long off = *pos;
	int error;

	fsdriver_dentry_init(&d.entry, data, bytes, buf, sizeof(buf));
	d.result = 0;
	error = fbsdvfs_readdir(ino, &off, dents_add, &d);
	if (error != 0)
		return service_error(error);
	if (d.result < 0)
		return d.result;
	*pos = off;
	return fsdriver_dentry_finish(&d.entry);
}

/* An end of 0 sets the size of the file; else clear a part of the file. */
static int
fs_trunc(ino_t ino, off_t start, off_t end)
{

	return mapcache_trunc(ino, start, end);
}

static int
fs_create(ino_t dir, char *name, mode_t mode, uid_t uid, gid_t gid,
    struct fsdriver_node *node)
{
	struct fbsdvfs_cred cred = { uid, gid };
	struct fbsdvfs_attr attr;
	int error;

	if ((error = fbsdvfs_create(dir, name, mode, &cred, &attr)) != 0)
		return service_error(error);
	mapcache_forget(attr.ino);
	attr_node(&attr, node);
	return OK;
}

static int
fs_mkdir(ino_t dir, char *name, mode_t mode, uid_t uid, gid_t gid)
{
	struct fbsdvfs_cred cred = { uid, gid };

	return service_error(fbsdvfs_mkdir(dir, name, mode, &cred));
}

static int
fs_mknod(ino_t dir, char *name, mode_t mode, uid_t uid, gid_t gid, dev_t rdev)
{
	struct fbsdvfs_cred cred = { uid, gid };

	return service_error(fbsdvfs_mknod(dir, name, mode, rdev, &cred));
}

static int
fs_link(ino_t dir, char *name, ino_t ino)
{

	return service_error(fbsdvfs_link(dir, name, ino));
}

static int
fs_unlink(ino_t dir, char *name, int call __unused)
{

	return service_error(fbsdvfs_remove(dir, name));
}

static int
fs_rmdir(ino_t dir, char *name, int call __unused)
{

	return service_error(fbsdvfs_rmdir(dir, name));
}

static int
fs_rename(ino_t odir, char *oname, ino_t ndir, char *nname)
{

	return service_error(fbsdvfs_rename(odir, oname, ndir, nname));
}

static int
fs_slink(ino_t dir, char *name, uid_t uid, gid_t gid,
    struct fsdriver_data *data, size_t bytes)
{
	struct fbsdvfs_cred cred = { uid, gid };
	char target[PATH_MAX];
	int r;

	if (bytes >= sizeof(target))
		return ENAMETOOLONG;
	if ((r = fsdriver_copyin(data, 0, target, bytes)) != OK)
		return r;
	target[bytes] = '\0';
	if (strlen(target) != bytes)
		return ENAMETOOLONG;
	return service_error(fbsdvfs_symlink(dir, name, target, &cred));
}

static ssize_t
fs_rdlink(ino_t ino, struct fsdriver_data *data, size_t bytes)
{
	char target[PATH_MAX];
	ssize_t len;
	int r;

	len = io_result(fbsdvfs_readlink(ino, target,
	    MIN(bytes, sizeof(target))));
	if (len > 0 && (r = fsdriver_copyout(data, 0, target, len)) != OK)
		return r;
	return len;
}

static int
fs_stat(ino_t ino, struct stat *st)
{
	struct fbsdvfs_attr a;
	int error;

	if ((error = fbsdvfs_getattr(ino, &a)) != 0)
		return service_error(error);
	st->st_mode = a.mode;
	st->st_nlink = a.nlink;
	st->st_uid = a.uid;
	st->st_gid = a.gid;
	st->st_rdev = S_ISBLK(a.mode) || S_ISCHR(a.mode) ?
	    (dev_t)a.rdev : NO_DEV;
	st->st_size = a.size;
	st->st_blocks = a.blocks;
	st->st_blksize = a.blksize;
	st->st_flags = a.flags;
	st->st_gen = a.gen;
	st->st_atimespec.tv_sec = a.atime;
	st->st_atimespec.tv_nsec = a.atimensec;
	st->st_mtimespec.tv_sec = a.mtime;
	st->st_mtimespec.tv_nsec = a.mtimensec;
	st->st_ctimespec.tv_sec = a.ctime;
	st->st_ctimespec.tv_nsec = a.ctimensec;
	st->st_birthtimespec.tv_sec = a.birthtime;
	st->st_birthtimespec.tv_nsec = a.birthtimensec;
	return OK;
}

/* Give the mode of a file after a change of it. */
static int
new_mode(ino_t ino, int error, mode_t *mode)
{
	struct fbsdvfs_attr attr;

	if (error == 0 && (error = fbsdvfs_getattr(ino, &attr)) == 0)
		*mode = attr.mode;
	return service_error(error);
}

/* A new owner clears the set-ID bits, as POSIX tells. */
static int
fs_chown(ino_t ino, uid_t uid, gid_t gid, mode_t *mode)
{
	int r;

	if ((r = new_mode(ino, fbsdvfs_chown(ino, uid, gid), mode)) != OK)
		return r;
	if (*mode & (S_ISUID | S_ISGID))
		r = new_mode(ino, fbsdvfs_chmod(ino,
		    *mode & ALLPERMS & ~(S_ISUID | S_ISGID)), mode);
	return r;
}

static int
fs_chmod(ino_t ino, mode_t *mode)
{

	return new_mode(ino, fbsdvfs_chmod(ino, *mode & ALLPERMS), mode);
}

static long
time_nsec(const struct timespec *ts)
{

	switch (ts->tv_nsec) {
	case UTIME_NOW:
		return FBSDVFS_TIME_NOW;
	case UTIME_OMIT:
		return FBSDVFS_TIME_OMIT;
	default:
		return ts->tv_nsec;
	}
}

static int
fs_utime(ino_t ino, struct timespec *atime, struct timespec *mtime)
{

	return service_error(fbsdvfs_utimes(ino, atime->tv_sec,
	    time_nsec(atime), mtime->tv_sec, time_nsec(mtime)));
}

static int
fs_mstatvfs(unsigned int mnt, struct statvfs *st)
{
	struct fbsdvfs_statfs s;
	int error;

	if ((error = fbsdvfs_statfs(mnt, &s)) != 0)
		return service_error(error);
	st->f_flag = ST_NOTRUNC;
	st->f_bsize = s.iosize;
	st->f_frsize = s.bsize;
	st->f_iosize = s.iosize;
	st->f_blocks = s.blocks;
	st->f_bfree = s.bfree;
	/* A negative number: the reserve for the superuser is in use. */
	st->f_bavail = s.bavail > 0 ? s.bavail : 0;
	st->f_bresvd = s.bfree - st->f_bavail;
	st->f_files = s.files;
	st->f_ffree = s.ffree;
	st->f_favail = s.ffree;
	st->f_namemax = s.namemax;
	return OK;
}

static int
fs_statvfs(struct statvfs *st)
{

	return fs_mstatvfs(0, st);
}

static void
fs_msync(unsigned int mnt)
{

	mapcache_sync(mnt);
	fbsdvfs_sync(mnt);
}

static void
fs_sync(void)
{

	fs_msync(0);
}

/* The functions that all file servers have. */
#define FS_FUNCTIONS						\
	.fdr_lookup = fs_lookup,				\
	.fdr_putnode = fs_putnode,				\
	.fdr_read = fs_read,					\
	.fdr_write = fs_write,					\
	.fdr_peek = fs_peek,					\
	.fdr_poke = fs_poke,					\
	.fdr_getdents = fs_getdents,				\
	.fdr_trunc = fs_trunc,					\
	.fdr_create = fs_create,				\
	.fdr_mkdir = fs_mkdir,					\
	.fdr_mknod = fs_mknod,					\
	.fdr_link = fs_link,					\
	.fdr_unlink = fs_unlink,				\
	.fdr_rmdir = fs_rmdir,					\
	.fdr_rename = fs_rename,				\
	.fdr_slink = fs_slink,					\
	.fdr_rdlink = fs_rdlink,				\
	.fdr_stat = fs_stat,					\
	.fdr_chown = fs_chown,					\
	.fdr_chmod = fs_chmod,					\
	.fdr_utime = fs_utime,					\
	.fdr_mountpt = fs_mountpt,

static const struct fsdriver disk_table = {
	.fdr_mount	= fs_mount,
	.fdr_unmount	= fs_unmount,
	.fdr_statvfs	= fs_statvfs,
	.fdr_sync	= fs_sync,
	.fdr_driver	= bdev_driver,
	.fdr_bread	= fs_bread,
	.fdr_bwrite	= fs_bread,
	.fdr_bpeek	= fs_bpeek,
	FS_FUNCTIONS
};

static const struct fsdriver named_table = {
	.fdr_mmount	= fs_mmount,
	.fdr_munmount	= fs_munmount,
	.fdr_mstatvfs	= fs_mstatvfs,
	.fdr_msync	= fs_msync,
	FS_FUNCTIONS
};

static const struct fsdriver *fs_table = &disk_table;

/*
 * The messages.
 */
static int
is_request(const message *m, int status)
{

	return !is_ipc_notify(status) && m->m_source == VFS_PROC_NR &&
	    IS_FS_RQ(TRNS_DEL_ID(m->m_type));
}

/* The leader does the requests that change the mount. */
static int
is_mount_request(const message *m)
{

	switch (TRNS_DEL_ID(m->m_type)) {
	case REQ_READSUPER:
	case REQ_UNMOUNT:
	case REQ_NEW_DRIVER:
		return TRUE;
	default:
		return FALSE;
	}
}

static void
msg_put(struct service_msg *msg)
{

	pthread_mutex_lock(&msg_lock);
	*msg_tail = msg;
	msg_tail = &msg->next;
	pthread_mutex_unlock(&msg_lock);
	(void)ipc_notify(leader_ep);
}

/* Give a message to the leader, and wake it. The leader frees the message. */
static void
to_leader(const message *m, int status, enum msg_kind kind)
{
	struct service_msg *msg;

	if ((msg = calloc(1, sizeof(*msg))) == NULL)
		panic("fbsdvfs: no memory for a message to the leader");
	msg->m = *m;
	msg->status = status;
	msg->kind = kind;
	msg_put(msg);
}

/* Let the leader do a request. Give the reply. */
static void
leader_call(const message *m, message *out)
{
	struct service_msg msg = { .m = *m, .kind = MSG_REQUEST };

	msg_put(&msg);
	pthread_mutex_lock(&msg_lock);
	while (!msg.done)
		pthread_cond_wait(&msg_done, &msg_lock);
	pthread_mutex_unlock(&msg_lock);
	*out = msg.m;
}

/* Do a request of VFS. */
static void
request(const message *m, message *out)
{

	if (is_mount_request(m))
		pthread_rwlock_wrlock(&mount_lock);
	else
		pthread_rwlock_rdlock(&mount_lock);
	fsdriver_call(fs_table, m, out);
	pthread_rwlock_unlock(&mount_lock);
}

/*
 * Send the reply of a request that the leader did for this thread. The
 * leader does not end before the reply is sent: after SIGTERM, the last
 * unmount ends the service.
 */
static void
pool_reply(message *out)
{

	if (_ipc_pool_sendnb(VFS_PROC_NR, out) != OK)
		to_leader(out, 0, MSG_REPLY);	/* VFS does not wait for it */
	pthread_mutex_lock(&msg_lock);
	pool_replies--;
	pthread_mutex_unlock(&msg_lock);
	(void)ipc_notify(leader_ep);
}

/* A thread of the pool. */
void
fbsdvfs_host_pool(void)
{
	message m, out;
	int r, status, reply = FALSE;

	for (;;) {
		if (reply) {
			/* The call uses one buffer for the two messages. */
			m = out;
			r = _ipc_pool_replyrec(VFS_PROC_NR, &m, &status);
			reply = FALSE;
			if (r != OK && r != EINTR) {
				/*
				 * VFS sent the request with SENDA, and does
				 * not wait for a message now.
				 */
				to_leader(&out, 0, MSG_REPLY);
				continue;
			}
		} else
			r = _ipc_pool_receive(ANY, &m, &status);
		if (r == EINTR)
			continue;
		if (r != OK)
			panic("fbsdvfs: POOLRECV: %d", r);
		if (!is_request(&m, status)) {
			to_leader(&m, status, MSG_OTHER);
			continue;
		}
		if (is_mount_request(&m)) {
			leader_call(&m, &out);
			pool_reply(&out);
			continue;
		}
		request(&m, &out);
		reply = TRUE;
	}
}

static void
leader_reply(message *m)
{
	int r;

	if ((r = asynsend(VFS_PROC_NR, m)) != OK)
		printf("%s: the reply to VFS gives %d\n", fs_type, r);
}

/*
 * Handle a message that is not for a thread of the pool. The pool also
 * receives the messages of SEF, for example the signal of RS that stops the
 * file server: they change the state of SEF, which only the leader uses.
 */
static void
leader_message(message *m, int status)
{
	message out;

	if (!is_request(m, status)) {
		if (is_ipc_notify(status) && m->m_source == VM_PROC_NR) {
			fbsdkpi_lowmem();	/* the caches give memory back */
			return;
		}
		if (!sef_handle_message(m, status) && fs_named)
			fbsdkpi_cdev_message(m, status);
		return;
	}
	request(m, &out);
	leader_reply(&out);
}

/* Handle the messages that the threads of the pool gave to the leader. */
static void
leader_queue(void)
{
	struct service_msg *msg, *next;

	pthread_mutex_lock(&msg_lock);
	msg = msg_head;
	msg_head = NULL;
	msg_tail = &msg_head;
	pthread_mutex_unlock(&msg_lock);
	for (; msg != NULL; msg = next) {
		next = msg->next;
		if (msg->kind == MSG_REQUEST) {
			message m = msg->m;

			request(&m, &msg->m);
			pthread_mutex_lock(&msg_lock);
			msg->done = TRUE;
			pool_replies++;
			pthread_cond_broadcast(&msg_done);
			pthread_mutex_unlock(&msg_lock);
			continue;		/* the thread has 'msg' */
		}
		if (msg->kind == MSG_REPLY)
			leader_reply(&msg->m);
		else
			leader_message(&msg->m, msg->status);
		free(msg);
	}
}

void
fbsdvfs_signal(int signo)
{
	unsigned int mnt;

	if (signo != SIGTERM)
		return;
	for (mnt = 0; mnt < FBSDVFS_MOUNTS; mnt++)
		if (is_mounted[mnt])
			fs_msync(mnt);
	running = FALSE;
	sef_cancel();
}

/*
 * The service ends after SIGTERM when it has no mount, and when no reply to
 * VFS waits.
 */
static int
service_done(void)
{
	int done;

	pthread_mutex_lock(&msg_lock);
	done = !running && nmounts == 0 && pool_replies == 0 &&
	    msg_head == NULL;
	pthread_mutex_unlock(&msg_lock);
	return done;
}

static void
service_run(void)
{
	message m;
	int r, status;

	leader_ep = sef_self();
	running = TRUE;
	service_disk_init();
	service_random_init();
	mapcache_init();
	fbsdkpi_log_kernel();
	fbsdkpi_init();
	if (lowmem && (r = vm_lowmem_notify()) != OK)
		printf("%s: no low-memory notification of VM: %d\n", fs_type,
		    r);
	if (fs_named)
		fbsdkpi_cdev_service();
	fbsdvfs_pool_start(POOL_THREADS);

	for (;;) {
		leader_queue();
		if (fs_named)
			fbsdkpi_cdev_work();
		if (service_done())
			break;
		if ((r = sef_receive_status(ANY, &m, &status)) != OK) {
			if (r == EINTR)
				continue;	/* sef_cancel() */
			panic("%s: sef_receive_status: %d", fs_type, r);
		}
		leader_message(&m, status);
	}
}

void
fbsdvfs_lowmem_notify(void)
{

	lowmem = TRUE;
}

void
fbsdvfs_service(const char *fstype)
{

	fs_type = fstype;
	service_run();
}

void
fbsdvfs_service_named(const char *fstype)
{

	fs_type = fstype;
	fs_named = TRUE;
	fs_table = &named_table;
	service_run();
}
