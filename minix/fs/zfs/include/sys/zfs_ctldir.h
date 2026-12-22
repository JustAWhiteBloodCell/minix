/*
 * The numbers of ".zfs" and ".zfs/snapshot". FreeBSD uses 1 and 2, which are
 * also object numbers: 2 can be a file of the dataset. VFS knows a file only
 * by its number, thus these are the numbers that OpenZFS uses on Linux.
 */
#ifndef _ZFS_MINIX_SYS_ZFS_CTLDIR_H_
#define _ZFS_MINIX_SYS_ZFS_CTLDIR_H_

#include_next <sys/zfs_ctldir.h>

#undef ZFSCTL_INO_ROOT
#undef ZFSCTL_INO_SNAPDIR
#define ZFSCTL_INO_ROOT		0x0000FFFFFFFFFFFFULL
#define ZFSCTL_INO_SNAPDIR	0x0000FFFFFFFFFFFDULL

#endif
