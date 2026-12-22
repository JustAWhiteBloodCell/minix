/*
 * MINIX-CS has no disk descriptions (/etc/disktab): newfs -T finds no disk.
 */
#include <sys/types.h>
#include <sys/disklabel.h>
#include <disktab.h>
#include <stddef.h>

struct disklabel *
getdiskbyname(const char *name __unused)
{

	return NULL;
}
