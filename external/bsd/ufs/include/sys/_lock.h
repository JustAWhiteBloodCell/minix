/*
 * The lock types of FreeBSD. ufs/ufs/extattr.h and ufs/ufs/ufsmount.h have
 * kernel structures with these types; the utilities do not use them.
 */
#ifndef _UFS_SYS__LOCK_H_
#define _UFS_SYS__LOCK_H_

struct mtx { int unused; };
struct sx { int unused; };

#endif /* !_UFS_SYS__LOCK_H_ */
