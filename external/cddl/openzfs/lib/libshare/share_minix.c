/*
 * libshare: MINIX-CS has no NFS server and no SMB server for ZFS. A dataset
 * is never shared, and the properties accept only "off".
 */
#include <errno.h>
#include <string.h>

#include <libshare.h>

#include "libshare_impl.h"

static int
share_enable(sa_share_impl_t share)
{
	(void) share;
	return (SA_NOT_SUPPORTED);
}

static int
share_disable(sa_share_impl_t share)
{
	(void) share;
	return (SA_OK);
}

static boolean_t
share_is_shared(sa_share_impl_t share)
{
	(void) share;
	return (B_FALSE);
}

static int
share_validate(const char *opts)
{
	return (strcmp(opts, "off") == 0 ? SA_OK : SA_NOT_SUPPORTED);
}

static int
share_commit(void)
{
	return (SA_OK);
}

const sa_fstype_t libshare_nfs_type = {
	.enable_share = share_enable,
	.disable_share = share_disable,
	.is_shared = share_is_shared,
	.validate_shareopts = share_validate,
	.commit_shares = share_commit,
};

const sa_fstype_t libshare_smb_type = {
	.enable_share = share_enable,
	.disable_share = share_disable,
	.is_shared = share_is_shared,
	.validate_shareopts = share_validate,
	.commit_shares = share_commit,
};
