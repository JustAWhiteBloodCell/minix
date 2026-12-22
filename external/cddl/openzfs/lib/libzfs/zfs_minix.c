/*
 * libzfs: the functions for MINIX-CS. The other systems have them in
 * lib/libzfs/os of OpenZFS.
 */
#include <sys/mntent.h>
#include <sys/stat.h>

/* MINIX-CS and libspl have different types with this name. */
#define iovec_t	minix_iovec_t
#include <minix/dmap.h>
#undef iovec_t
#include <minix/paths.h>

#include <errno.h>
#include <fcntl.h>
#include <libintl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <libzfs.h>
#include <libzutil.h>
#include <libzfs_impl.h>

/* mount(2) of MINIX-CS. <sys/mount.h> conflicts with the one of libspl. */
#define SRV_EXISTING	0x002	/* MS_EXISTING: use the running service */
#define SRV_SOURCE	0x004	/* MS_SOURCE: the source is a name */
extern int minix_mount(char *special, char *name, int mountflags,
    int srvflags, char *type, char *args);
extern int minix_umount(const char *name, int srvflags);

#define ZFS_SERVICE	"/usr/service/zfs"

const char *
libzfs_error_init(int error)
{
	static __thread char msg[ERRBUFLEN];

	if (access(ZFS_DEV, F_OK) != 0)
		(void) snprintf(msg, sizeof (msg), dgettext(TEXT_DOMAIN,
		    "The ZFS service does not run."));
	else
		(void) snprintf(msg, sizeof (msg), "%s", zfs_strerror(error));
	return (msg);
}

/* The ZFS service makes /dev/zfs. Start it when it does not run. */
int
libzfs_load_module(void)
{
	char major[16];
	char *argv[] = { __UNCONST(_PATH_MINIX_SERVICE), __UNCONST("up"),
	    __UNCONST(ZFS_SERVICE), __UNCONST("-major"), major, NULL };
	int i;

	if (access(ZFS_DEV, F_OK) == 0)
		return (0);
	(void) snprintf(major, sizeof (major), "%d", ZFS_MAJOR);
	if (libzfs_run_process(argv[0], argv, STDERR_VERBOSE) != 0)
		return (ENXIO);
	/* devfs makes the node after the service gives it the list. */
	for (i = 0; i < 100; i++) {
		if (access(ZFS_DEV, F_OK) == 0)
			return (0);
		(void) usleep(100000);
	}
	return (ENXIO);
}

/* A pool uses a disk as it is: ZFS makes no partition table. */
int
zpool_label_disk(libzfs_handle_t *hdl, zpool_handle_t *zhp, const char *name)
{
	(void) hdl, (void) zhp, (void) name;
	return (0);
}

int
zpool_relabel_disk(libzfs_handle_t *hdl, const char *path, const char *msg)
{
	(void) hdl, (void) path, (void) msg;
	return (0);
}

int
find_shares_object(differ_info_t *di)
{
	(void) di;
	return (0);
}

int
zfs_destroy_snaps_nvl_os(libzfs_handle_t *hdl, nvlist_t *snaps)
{
	(void) hdl, (void) snaps;
	return (0);
}

/* The service does not give its version. */
char *
zfs_version_kernel(void)
{
	errno = ENOTSUP;
	return (NULL);
}

int
do_mount(zfs_handle_t *zhp, const char *mntpt, const char *opts, int flags)
{
	(void) opts;
	flags &= MNT_RDONLY;
	return (minix_mount(__UNCONST(zfs_get_name(zhp)),
	    __UNCONST(mntpt), flags, SRV_EXISTING | SRV_SOURCE,
	    __UNCONST("zfs"), __UNCONST("")) != 0 ? errno : 0);
}

int
unmount(const char *path, int flags)
{
	(void) flags;
	return (minix_umount(path, SRV_EXISTING));
}

int
do_unmount(zfs_handle_t *zhp, const char *mntpt, int flags)
{
	(void) zhp;
	return (unmount(mntpt, flags) != 0 ? errno : 0);
}

int
zfs_mount_setattr(zfs_handle_t *zhp, uint32_t nspflags)
{
	(void) nspflags;
	return (zfs_mount(zhp, MNTOPT_REMOUNT, 0));
}

int
zfs_mount_delegation_check(void)
{
	return (0);
}

void
zpool_disable_datasets_os(zpool_handle_t *zhp, boolean_t force)
{
	(void) zhp, (void) force;
}

void
zpool_disable_volume_os(const char *name)
{
	(void) name;
}

/*
 * MINIX-CS has no timer_create(2). Without it, "zfs send -v" does not show the
 * progress.
 */
int
timer_create(clockid_t clock, struct sigevent *restrict event,
    timer_t *restrict timer)
{
	(void) clock, (void) event, (void) timer;
	errno = ENOTSUP;
	return (-1);
}

int
timer_settime(timer_t timer, int flags, const struct itimerspec *restrict value,
    struct itimerspec *restrict old)
{
	(void) timer, (void) flags, (void) value, (void) old;
	errno = EINVAL;
	return (-1);
}

int
timer_delete(timer_t timer)
{
	(void) timer;
	errno = EINVAL;
	return (-1);
}
