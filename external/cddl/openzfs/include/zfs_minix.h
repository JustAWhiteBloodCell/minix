/*
 * This header comes before each file of OpenZFS. It gives the configuration
 * and the names of FreeBSD that MINIX-CS does not have. __FreeBSD__ is not
 * defined: the code for it uses sysctl(3) and libgeom.
 */
#ifndef ZFS_MINIX_H
#define ZFS_MINIX_H

#include "../dist/freebsd/zfs_config.h"

#ifndef __ASSEMBLER__

#include <sys/types.h>
#include <sysinc/sys/param.h>
#include <sysinc/sys/uio.h>
#include <sysinc/errno.h>
#include <sysinc/machine/int_fmtio.h>
#include <sys/time.h>
#include <sys/stat.h>
#include <pthread.h>
#include <signal.h>
#include <string.h>

/* OpenZFS has its own functions with these names. */
#define _SYS_SPECIFICDATA_H_
typedef struct { void *d; } specificdata_reference;
#define _SYS_MALLOC_H_
#define explicit_memset zfs_explicit_memset
#undef roundup2
#undef FALSE
#undef TRUE
typedef enum uio_seg zfs_uio_seg_t;

#ifndef PTHREAD_STACK_MIN
#define PTHREAD_STACK_MIN 16384
#endif
/* The handlers of the programs get no siginfo_t. */
#ifndef SA_SIGINFO
#define SA_SIGINFO 0
#endif
#ifndef nitems
#define nitems(a) (sizeof(a) / sizeof((a)[0]))
#endif
/* FreeBSD has two arguments, NetBSD three. */
#define pthread_setname_np(t, n) (0)

#define MNTOPT_SETUID	"setuid"
#define MNTOPT_NOSETUID	"nosetuid"

#ifndef _PATH_DEVZERO
#define _PATH_DEVZERO	"/dev/zero"
#endif
#define MAXOFFSET_T	__type_max(off_t)

/* off_t has 64 bits. */
#define dirent64	dirent
#define readdir64	readdir
#define open64		open
#define pwrite64	pwrite
#define pread64		pread
#define ftruncate64	ftruncate
#define lseek64		lseek
#define stat64		stat
#define fstat64		fstat
#define lstat64		lstat

#include "../dist/include/os/freebsd/spl/sys/ccompile.h"

/* lib/libspl/compat.c */
int fstat64_blk(int, struct stat *);
unsigned int libspl_gettid(void);
const char *libspl_getprogname(void);
void libspl_getthreadname(char *, size_t);

#endif /* !__ASSEMBLER__ */
#endif
