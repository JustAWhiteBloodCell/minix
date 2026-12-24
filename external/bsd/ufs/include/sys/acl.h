/*
 * The POSIX.1e ACL interface of FreeBSD for restore(8). MINIX-CS does not have
 * ACLs: each call fails with EOPNOTSUPP, and restore tells that it cannot set
 * the ACL of the file.
 */
#ifndef _UFS_COMPAT_SYS_ACL_H_
#define _UFS_COMPAT_SYS_ACL_H_

#include <errno.h>

#define	POSIX1E_ACL_ACCESS_EXTATTR_NAME		"posix1e.acl_access"
#define	POSIX1E_ACL_DEFAULT_EXTATTR_NAME	"posix1e.acl_default"

#define	ACL_TYPE_ACCESS		0x00000002
#define	ACL_TYPE_DEFAULT	0x00000003

typedef int	acl_type_t;
typedef void	*acl_t;

static inline int
acl_set_fd(int fd __unused, acl_t acl __unused)
{
	errno = EOPNOTSUPP;
	return (-1);
}

static inline int
acl_set_file(const char *path __unused, acl_type_t type __unused,
    acl_t acl __unused)
{
	errno = EOPNOTSUPP;
	return (-1);
}

static inline int
acl_set_link_np(const char *path __unused, acl_type_t type __unused,
    acl_t acl __unused)
{
	errno = EOPNOTSUPP;
	return (-1);
}

#endif /* !_UFS_COMPAT_SYS_ACL_H_ */
