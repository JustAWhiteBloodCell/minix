/*
 * The volumes of ZFS (zvol): the service does not make block devices for
 * them. zvol.c of OpenZFS calls these functions of the system.
 */
#include <sys/zfs_context.h>
#include <sys/dataset_kstats.h>
#include <sys/dmu_objset.h>
#include <sys/zfs_rlock.h>
#include <sys/zvol.h>
#include <sys/zvol_impl.h>

SYSCTL_DECL(_vfs_zfs);
SYSCTL_NODE(_vfs_zfs, OID_AUTO, vol, CTLFLAG_RW, 0, "ZFS VOLUME");

int
zvol_init(void)
{

	return (zvol_init_impl());
}

void
zvol_fini(void)
{

	zvol_fini_impl();
}

int
zvol_busy(void)
{

	return (0);
}

int
zvol_os_create_minor(const char *name __unused)
{

	return (SET_ERROR(ENOTSUP));
}

/* There is no volume with a device, thus nothing calls these functions. */
void
zvol_os_free(zvol_state_t *zv __unused)
{
}

void
zvol_os_remove_minor(zvol_state_t *zv __unused)
{
}

int
zvol_os_rename_minor(zvol_state_t *zv __unused, const char *newname __unused)
{

	return (0);
}

int
zvol_os_update_volsize(zvol_state_t *zv __unused, uint64_t volsize __unused)
{

	return (0);
}

boolean_t
zvol_os_is_zvol(const char *path __unused)
{

	return (B_FALSE);
}

void
zvol_os_set_disk_ro(zvol_state_t *zv __unused, int flags __unused)
{
}

void
zvol_os_set_capacity(zvol_state_t *zv __unused, uint64_t capacity __unused)
{
}

void
zvol_wait_close(zvol_state_t *zv __unused)
{
}
