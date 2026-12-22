/*
 * The types of the system and of Solaris. longlong_t, u_longlong_t and pri_t
 * of NetBSD have other sizes.
 */
#ifndef ZFS_MINIX_SYS_TYPES_H
#define ZFS_MINIX_SYS_TYPES_H
#define longlong_t	nb_longlong_t
#define u_longlong_t	nb_u_longlong_t
#define pri_t		nb_pri_t
#include <sysinc/sys/types.h>
#undef longlong_t
#undef u_longlong_t
#undef pri_t
#include <sysinc/stdint.h>
typedef off_t loff_t;
#include <zfsdist/lib/libspl/include/sys/types.h>
#endif
