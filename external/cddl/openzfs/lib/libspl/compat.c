/*
 * Functions that the user emulation of OpenZFS needs and that MINIX-CS does
 * not have, or has with a different interface.
 */
#include <sys/ioctl.h>
#include <sys/stat.h>

#include <machine/partition.h>
#include <minix/partition.h>

#include <dlfcn.h>
#include <elf.h>
#include <limits.h>
#include <lwp.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <sys/systeminfo.h>
#include <zone.h>

/* assert.c uses these names. For Linux and FreeBSD they are macros. */
unsigned int
libspl_gettid(void)
{
	return (_lwp_self());
}

const char *
libspl_getprogname(void)
{
	return (getprogname());
}

void
libspl_getthreadname(char *buf, size_t len)
{
	(void) strlcpy(buf, getprogname(), len);
}

/* The path of the program. exec() gives it in the auxiliary vector. */
ssize_t
getexecname_impl(char *execname)
{
	const AuxInfo *aux;

	for (aux = _dlauxinfo(); aux != NULL && aux->a_type != AT_NULL; aux++) {
		if (aux->a_type == AT_SUN_EXECNAME &&
		    realpath((const char *)(uintptr_t)aux->a_v, execname) !=
		    NULL)
			return (strlen(execname));
	}
	return (-1);
}

/* As fstat(), and st_size is the size of a disk. */
int
fstat64_blk(int fd, struct stat *st)
{
	struct part_geom geom;

	if (fstat(fd, st) != 0)
		return (-1);
	if (S_ISBLK(st->st_mode)) {
		if (ioctl(fd, DIOCGETP, &geom) != 0)
			return (-1);
		st->st_size = geom.size;
	}
	return (0);
}

/*
 * The ID of the computer has 32 bits. gethostid(3) gives a negative number if
 * the upper bit is set, but the kernel part of ZFS writes a positive number in
 * the pools. The two must be equal: otherwise a pool looks like the pool of a
 * different computer.
 */
unsigned long
get_system_hostid(void)
{
	return ((uint32_t)gethostid());
}

/* MINIX-CS has no jails. */
zoneid_t
getzoneid(void)
{
	return (GLOBAL_ZONEID);
}
