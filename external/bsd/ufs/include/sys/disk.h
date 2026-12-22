/* sys/disk.h of FreeBSD: the ioctls of a disk. */
#ifndef _UFS_SYS_DISK_H_
#define _UFS_SYS_DISK_H_

#include <sys/ioctl.h>
#include <sys/dkio.h>

/* Tell the disk that a range (offset, length) has no data. The block
 * drivers do not have this ioctl: it gives an error. */
#define	DIOCGDELETE	_IOW('d', 136, off_t[2])

#endif /* !_UFS_SYS_DISK_H_ */
