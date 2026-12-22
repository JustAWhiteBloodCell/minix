/*
 * zpool(8): the functions for the disks of MINIX-CS. The other systems have
 * them in cmd/zpool/os of OpenZFS.
 */
#include <errno.h>
#include <paths.h>
#include <stdio.h>
#include <string.h>

#include <libzfs.h>
#include <libzutil.h>

#include "zpool_util.h"

int
check_file(const char *file, boolean_t force, boolean_t isspare)
{
	return (check_file_generic(file, force, isspare));
}

/* Examine if a pool has the disk. */
int
check_device(const char *name, boolean_t force, boolean_t isspare,
    boolean_t iswholedisk)
{
	char path[MAXPATHLEN];

	(void) iswholedisk;
	(void) snprintf(path, sizeof (path), "%s%s",
	    name[0] == '/' ? "" : _PATH_DEV, name);
	return (check_file(path, force, isspare));
}

boolean_t
check_sector_size_database(char *path, int *sector_size)
{
	(void) path, (void) sector_size;
	return (B_FALSE);
}

void
after_zpool_upgrade(zpool_handle_t *zhp)
{
	(void) zhp;
}

/* There is no control of the power of a disk. */
int
zpool_power_current_state(zpool_handle_t *zhp, char *vdev)
{
	(void) zhp, (void) vdev;
	return (-1);
}

int
zpool_power(zpool_handle_t *zhp, char *vdev, boolean_t turn_on)
{
	(void) zhp, (void) vdev, (void) turn_on;
	return (ENOTSUP);
}
