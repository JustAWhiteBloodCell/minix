/*
 * Calls of restore(8) that MINIX-CS does not have: file flags, extended
 * attributes and undelete. Each call fails with EOPNOTSUPP. restore then
 * tells that it cannot set the flags or the attributes of a file, and restores
 * its data, owner, mode and times.
 */
#include <sys/types.h>
#include <sys/stat.h>
#include <sys/extattr.h>
#include <errno.h>
#include <unistd.h>

static int
not_supported(void)
{
	errno = EOPNOTSUPP;
	return (-1);
}

int
chflags(const char *path __unused, unsigned long flags __unused)
{
	return (not_supported());
}

int
fchflags(int fd __unused, unsigned long flags __unused)
{
	return (not_supported());
}

int
undelete(const char *path __unused)
{
	return (not_supported());
}

int
extattr_set_fd(int fd __unused, int attrnamespace __unused,
    const char *attrname __unused, const void *data __unused,
    size_t nbytes __unused)
{
	return (not_supported());
}

int
extattr_set_file(const char *path __unused, int attrnamespace __unused,
    const char *attrname __unused, const void *data __unused,
    size_t nbytes __unused)
{
	return (not_supported());
}

int
extattr_set_link(const char *path __unused, int attrnamespace __unused,
    const char *attrname __unused, const void *data __unused,
    size_t nbytes __unused)
{
	return (not_supported());
}
