/*
 * The interfaces of FreeBSD that the UFS utilities use and that MINIX-CS
 * does not have, or has with a different form. The compiler includes this
 * file before each file of the utilities (-include). The functions are in
 * lib/libufs/compat.c.
 */
#ifndef _UFS_FBSD_COMPAT_H_
#define _UFS_FBSD_COMPAT_H_

#include <sys/cdefs.h>
#include <sys/types.h>
#include <sys/param.h>
#include <sys/endian.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <time.h>
#include <unistd.h>

#ifndef __FBSDID
#define	__FBSDID(s)
#endif
#ifndef __DECONST
#define	__DECONST(type, var)	((type)__UNCONST(var))
#endif
#ifndef __offsetof
#define	__offsetof(type, field)	offsetof(type, field)
#endif
#ifndef __dead2
#define	__dead2			__dead
#endif
#ifndef __printf0like
#define	__printf0like(a, b)	__printflike(a, b)
#endif

/* The version of the FreeBSD kernel that the UFS server (minix/fs/ufs) has:
 * it tells which check hashes the server writes. */
#define	getosreldate()		1502000
#define	P_OSREL_CK_CYLGRP	1200046
#define	P_OSREL_CK_SUPERBLOCK	1300000
#define	P_OSREL_CK_INODE	1300005
#define	P_OSREL_CK_INDIR	1300000
#define	P_OSREL_CK_DIR		1300000

/*
 * statfs(2) of FreeBSD is statvfs(2). The utilities use the names and the
 * flags of a mount only.
 */
#define	statfs			statvfs
#define	f_flags			f_flag

/* Mount flags of FreeBSD that MINIX-CS does not have: never set. */
#ifndef MNT_SOFTDEP
#define	MNT_SOFTDEP		0
#endif
#ifndef MNT_ROOTFS
#define	MNT_ROOTFS		0
#endif

/*
 * A disk is a character device on FreeBSD and a block device on MINIX-CS.
 * The utilities get the type that they look for.
 */
static __inline int
ufs_disk_type(int r, struct stat *st)
{

	if (r == 0 && S_ISBLK(st->st_mode))
		st->st_mode = (st->st_mode & ~S_IFMT) | S_IFCHR;
	return (r);
}
#define	stat(path, st)		ufs_disk_type(stat((path), (st)), (st))
#define	fstat(fd, st)		ufs_disk_type(fstat((fd), (st)), (st))

/* The export arguments of ufs/ufs/ufsmount.h. */
struct oexport_args { int unused; };

/* growfs(8) of a mounted file system: MINIX-CS does not have the device. */
#define	_PATH_UFSSUSPEND	"/dev/ufssuspend"

/* dump -L of a mounted file system: MINIX-CS does not have UFS snapshots. */
#define	_PATH_MKSNAP_FFS	"/sbin/mksnap_ffs"

/* The names of sys/extattr.h of FreeBSD that NetBSD does not have. */
#define	EXTATTR_NAMESPACE_EMPTY	0x00000000
#define	EXTATTR_NAMESPACE_NAMES	{ "empty", "user", "system" }
#define	EXTATTR_MAXNAMELEN	NAME_MAX

/* dump tells the operators with wall(1). */
#define	_PATH_WALL		"/usr/bin/wall"

#ifndef nitems
#define	nitems(a)		__arraycount(a)
#endif

/* The clocks of FreeBSD with a different precision. */
#define	CLOCK_REALTIME_PRECISE	CLOCK_REALTIME
#define	CLOCK_REALTIME_FAST	CLOCK_REALTIME

/* A check hash is not correct. */
#ifndef EINTEGRITY
#define	EINTEGRITY		EBADMSG
#endif

/* An error in the program. */
#ifndef EDOOFUS
#define	EDOOFUS			EINVAL
#endif

/* The system file flag "do not delete" of FreeBSD (sys/stat.h). */
#ifndef SF_NOUNLINK
#define	SF_NOUNLINK		0x00100000
#endif

/* The number of the highest bit that is set, from 1; 0 if none is set. */
static __inline int
fls(int mask)
{

	return (mask == 0 ? 0 : 32 - __builtin_clz((unsigned int)mask));
}

/* nmount(2) of FreeBSD: gives EOPNOTSUPP. */
struct iovec;
int	nmount(struct iovec *, unsigned int, int);
void	*reallocarray(void *, size_t, size_t);

#endif /* !_UFS_FBSD_COMPAT_H_ */
