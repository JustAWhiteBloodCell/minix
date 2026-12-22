/* The user emulation does not mount: MINIX-CS has no struct statfs. */
#ifndef ZFS_MINIX_SYS_MOUNT_H
#define ZFS_MINIX_SYS_MOUNT_H
#include <sys/fstypes.h>
#include <sys/statvfs.h>
#define MS_FORCE	1
#define MS_OVERLAY	0
#endif
