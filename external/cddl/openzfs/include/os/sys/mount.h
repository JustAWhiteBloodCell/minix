/*
 * The mounted file systems. OpenZFS uses the interface of FreeBSD, struct
 * statfs: it is struct statvfs of MINIX-CS with other names.
 */
#ifndef ZFS_MINIX_SYS_MOUNT_H
#define ZFS_MINIX_SYS_MOUNT_H

#include <sys/fstypes.h>
#include <sys/statvfs.h>

#define MFSNAMELEN		_VFS_NAMELEN
#define MNAMELEN		_VFS_MNAMELEN

#define statfs			statvfs
#define f_flags			f_flag
#define getfsstat(b, n, f)	getvfsstat(b, n, ST_NOWAIT)

/*
 * The type of a file system as a number. statvfs(2) gives only the name, thus
 * the type is always "not ZFS".
 */
struct statfs64 {
	long	f_type;
};
#define statfs64(path, st)	((st)->f_type = 0, 0)

/* zfs_minix.c of libzfs: unmount, and let the ZFS service run. */
int unmount(const char *path, int flags);

/* The flags of libzfs for a mount. */
#define MS_FORCE		MNT_FORCE
#define MS_OVERLAY		0x20000000
#define MS_CRYPT		0x40000000

#endif
