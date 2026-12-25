/*
 * The ZFS service: OpenZFS on libfbsdvfs and libfbsdkpi. See docs/zfs.md.
 */
#include <minix/drivers.h>

#include <unistd.h>

#include <fbsdkpi/fbsdvfs.h>

#include "zfs_host.h"

int
main(int argc, char *argv[])
{

	env_setargs(argc, argv);
	sef_setcb_signal_handler(fbsdvfs_signal);
	sef_startup();
	zfs_set_hostid(gethostid());

	/*
	 * The SYSINITs start ZFS and make /dev/zfs. The source of a mount is
	 * the name of a dataset.
	 */
	fbsdvfs_lowmem_notify();	/* the ARC gives memory back */
	fbsdvfs_service_named("zfs");

	/* Write the changes of all pools to their disks. */
	zfs_service_stop();
	return 0;
}
