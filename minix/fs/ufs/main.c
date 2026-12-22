/*
 * The UFS file server: UFS1 and UFS2 of FreeBSD (sys/ufs) on libfbsdvfs. See
 * docs/ufs.md.
 */
#include <minix/drivers.h>

#include <fbsdkpi/fbsdvfs.h>

int
main(int argc, char *argv[])
{

	env_setargs(argc, argv);
	sef_setcb_signal_handler(fbsdvfs_signal);
	sef_startup();

	/* FreeBSD names its file system type of UFS "ufs" (VFS_SET()). */
	fbsdvfs_service("ufs");
	return 0;
}
