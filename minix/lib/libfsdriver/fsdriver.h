#ifndef _LIBFSDRIVER_FSDRIVER_H
#define _LIBFSDRIVER_FSDRIVER_H

#include <minix/drivers.h>
#include <minix/fsdriver.h>
#include <minix/vfsif.h>
#include <sys/mman.h>
#include <assert.h>
#include <string.h>

#define ROOT_UID	0	/* user ID of superuser */

extern int fsdriver_putnode(const struct fsdriver * __restrict,
	const message * __restrict, message * __restrict);
extern int fsdriver_slink(const struct fsdriver * __restrict,
	const message * __restrict, message * __restrict);
extern int fsdriver_trunc(const struct fsdriver * __restrict,
	const message * __restrict, message * __restrict);
extern int fsdriver_chown(const struct fsdriver * __restrict,
	const message * __restrict, message * __restrict);
extern int fsdriver_chmod(const struct fsdriver * __restrict,
	const message * __restrict, message * __restrict);
extern int fsdriver_inhibread(const struct fsdriver * __restrict,
	const message * __restrict, message * __restrict);
extern int fsdriver_stat(const struct fsdriver * __restrict,
	const message * __restrict, message * __restrict);
extern int fsdriver_utime(const struct fsdriver * __restrict,
	const message * __restrict, message * __restrict);
extern int fsdriver_statvfs(const struct fsdriver * __restrict,
	const message * __restrict, message * __restrict);
extern int fsdriver_bread(const struct fsdriver * __restrict,
	const message * __restrict, message * __restrict);
extern int fsdriver_bwrite(const struct fsdriver * __restrict,
	const message * __restrict, message * __restrict);
extern int fsdriver_unlink(const struct fsdriver * __restrict,
	const message * __restrict, message * __restrict);
extern int fsdriver_rmdir(const struct fsdriver * __restrict,
	const message * __restrict, message * __restrict);
extern int fsdriver_unmount(const struct fsdriver * __restrict,
	const message * __restrict, message * __restrict);
extern int fsdriver_sync(const struct fsdriver * __restrict,
	const message * __restrict, message * __restrict);
extern int fsdriver_newdriver(const struct fsdriver * __restrict,
	const message * __restrict, message * __restrict);
extern int fsdriver_flush(const struct fsdriver * __restrict,
	const message * __restrict, message * __restrict);
extern int fsdriver_read(const struct fsdriver * __restrict,
	const message * __restrict, message * __restrict);
extern int fsdriver_write(const struct fsdriver * __restrict,
	const message * __restrict, message * __restrict);
extern int fsdriver_mknod(const struct fsdriver * __restrict,
	const message * __restrict, message * __restrict);
extern int fsdriver_mkdir(const struct fsdriver * __restrict,
	const message * __restrict, message * __restrict);
extern int fsdriver_create(const struct fsdriver * __restrict,
	const message * __restrict, message * __restrict);
extern int fsdriver_link(const struct fsdriver * __restrict,
	const message * __restrict, message * __restrict);
extern int fsdriver_rename(const struct fsdriver * __restrict,
	const message * __restrict, message * __restrict);
extern int fsdriver_lookup(const struct fsdriver * __restrict,
	const message * __restrict, message * __restrict);
extern int fsdriver_mountpoint(const struct fsdriver * __restrict,
	const message * __restrict, message * __restrict);
extern int fsdriver_readsuper(const struct fsdriver * __restrict,
	const message * __restrict, message * __restrict);
extern int fsdriver_newnode(const struct fsdriver * __restrict,
	const message * __restrict, message * __restrict);
extern int fsdriver_rdlink(const struct fsdriver * __restrict,
	const message * __restrict, message * __restrict);
extern int fsdriver_getdents(const struct fsdriver * __restrict,
	const message * __restrict, message * __restrict);
extern int fsdriver_peek(const struct fsdriver * __restrict,
	const message * __restrict, message * __restrict);
extern int fsdriver_poke(const struct fsdriver * __restrict,
	const message * __restrict, message * __restrict);
extern int fsdriver_bpeek(const struct fsdriver * __restrict,
	const message * __restrict, message * __restrict);

extern int fsdriver_getname(endpoint_t endpt, cp_grant_id_t grant, size_t len,
	char *name, size_t size, int not_empty);

/* The state of a mount. Only the leader changes it, for REQ_READSUPER and
 * REQ_UNMOUNT; 'vmcache' is also set by the threads.
 */
struct fsdriver_mount {
	int used;
	int vmcache;		/* have we used the VM cache? */
	dev_t dev;
	ino_t root;
};

extern struct fsdriver_mount fsdriver_mounts[];
extern int fsdriver_mounted;
extern struct fsdriver_mount *fsdriver_mount_of(
	const struct fsdriver * __restrict fdp, ino_t ino_nr);
extern int fsdriver_threaded;

extern void fsdriver_threads_start(unsigned int n, void (*func)(void *));
extern endpoint_t fsdriver_thread_self(void);
extern void fsdriver_park(void);
extern void fsdriver_unpark(endpoint_t lid);
extern void fsdriver_loop(const struct fsdriver *fdp, void (*before)(void));
extern int (*fsdriver_callvec[])(const struct fsdriver * __restrict,
	const message * __restrict, message * __restrict);

#endif /* !_LIBFSDRIVER_FSDRIVER_H */
