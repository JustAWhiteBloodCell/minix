/*
 * Functions of the driver interface of Solaris that ZFS uses. The header of
 * OpenZFS for the FreeBSD kernel has the GPL: this one replaces it. The
 * functions are in module/os/freebsd/spl of OpenZFS.
 */
#ifndef ZFS_MINIX_SYS_SUNDDI_H
#define ZFS_MINIX_SYS_SUNDDI_H

#include <sys/types.h>
#include <sys/cred.h>
#include <sys/mutex.h>
#include <sys/kmem.h>
#include <sys/u8_textprep.h>
#include <sys/vnode.h>

/* The result of a function of a driver. */
#define DDI_SUCCESS	0
#define DDI_FAILURE	(-1)

int	ddi_strtol(const char *, char **, int, long *);
int	ddi_strtoll(const char *, char **, int, long long *);
int	ddi_strtoull(const char *, char **, int, unsigned long long *);

/* Copy between the service and the program that called it. */
int	ddi_copyin(const void *from, void *to, size_t len, int flags);
int	ddi_copyout(const void *from, void *to, size_t len, int flags);

void	ddi_sysevent_init(void);

#endif
