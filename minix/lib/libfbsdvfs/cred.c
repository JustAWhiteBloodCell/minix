/*
 * libfbsdvfs: credentials and privileges.
 *
 * VFS examines the permissions of a request before it sends the request.
 * Thus the file system runs with the privileges of the superuser. The
 * credential of a request tells who owns a new file.
 *
 * A request of a character device comes directly from a program: it has only
 * the privileges of its user (FBSDVFS_CRED_USER).
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/jail.h>
#include <sys/kernel.h>
#include <sys/lock.h>
#include <sys/malloc.h>
#include <sys/mount.h>
#include <sys/mutex.h>
#include <sys/priv.h>
#include <sys/proc.h>
#include <sys/resource.h>
#include <sys/resourcevar.h>
#include <sys/sx.h>
#include <sys/ucred.h>

#include "vfsshim.h"

static MALLOC_DEFINE(M_CRED, "cred", "credentials");

struct prison prison0 = {
	.pr_name = "0",
	.pr_path = "/",
	.pr_securelevel = -1,
};
struct sx allprison_lock;
SX_SYSINIT(allprison_lock, &allprison_lock, "allprison");
int	ngroups_max = NGROUPS_MAX;

struct ucred fbsdvfs_root_cred = {
	.cr_ref = 1,
	.cr_prison = &prison0,
	.cr_groups = fbsdvfs_root_cred.cr_smallgroups,
	.cr_agroups = CRED_SMALLGROUPS_NB,
};

/* VFS applies the resource limits of a process: a thread here has none. */
static struct plimit no_limits = {
	.pl_rlimit = {
		[0 ... RLIM_NLIMITS - 1] = { RLIM_INFINITY, RLIM_INFINITY },
	},
	.pl_refcnt = 1,
};

/* Give the current thread what the file system reads from a thread. */
void
fbsdvfs_thread_init(void)
{

	curthread->td_ucred = &fbsdvfs_root_cred;
	curthread->td_limit = &no_limits;
}

static void
cred_init(void *arg __unused)
{

	thread0.td_ucred = &fbsdvfs_root_cred;
	thread0.td_proc = &proc0;
	proc0.p_ucred = &fbsdvfs_root_cred;
	thread0.td_limit = &no_limits;
	proc0.p_limit = &no_limits;
	fbsdvfs_thread_init();
}
SYSINIT(fbsdvfs_cred, SI_SUB_LOCK, SI_ORDER_ANY, cred_init, NULL);

struct ucred *
fbsdvfs_crget(uid_t uid, gid_t gid)
{
	struct ucred *cr;

	cr = malloc(sizeof(*cr), M_CRED, M_WAITOK | M_ZERO);
	cr->cr_ref = 1;
	cr->cr_uid = cr->cr_ruid = cr->cr_svuid = uid;
	cr->cr_gid = cr->cr_rgid = cr->cr_svgid = gid;
	cr->cr_prison = &prison0;
	cr->cr_groups = cr->cr_smallgroups;
	cr->cr_agroups = CRED_SMALLGROUPS_NB;
	return (cr);
}

struct ucred *
crhold(struct ucred *cr)
{

	atomic_add_long(&cr->cr_ref, 1);
	return (cr);
}

void
crfree(struct ucred *cr)
{

	if (atomic_fetchadd_long(&cr->cr_ref, -1) == 1)
		free(cr, M_CRED);
}

struct ucred *
crdup(struct ucred *cr)
{

	struct ucred *new;

	new = fbsdvfs_crget(cr->cr_uid, cr->cr_gid);
	new->cr_flags = cr->cr_flags;
	new->cr_ngroups = cr->cr_ngroups;
	memcpy(new->cr_groups, cr->cr_groups,
	    cr->cr_ngroups * sizeof(cr->cr_groups[0]));
	return (new);
}

bool
groupmember(gid_t gid, const struct ucred *cred)
{

	int i;

	if (cred->cr_gid == gid)
		return (true);
	for (i = 0; i < cred->cr_ngroups; i++)
		if (cred->cr_groups[i] == gid)
			return (true);
	return (false);
}

/*
 * A write request does not tell its user. Thus no user gets the blocks that
 * the file system keeps free (tunefs -m): the free blocks keep the file
 * system fast.
 */
int
priv_check_cred(struct ucred *cred, int priv)
{

	if ((cred->cr_flags & FBSDVFS_CRED_USER) != 0 && cred->cr_uid != 0)
		return (EPERM);
	return (priv == PRIV_VFS_BLOCKRESERVE ? EPERM : 0);
}

int
priv_check_cred_vfs_lookup_nomac(struct ucred *cred __unused)
{

	return (0);
}

int
priv_check_cred_vfs_generation(struct ucred *cred __unused)
{

	return (0);
}

int
securelevel_gt(struct ucred *cr __unused, int level __unused)
{

	return (0);
}

/* jail(9): there is only prison0. */
int
prison_check(struct ucred *cred1 __unused, struct ucred *cred2 __unused)
{

	return (0);
}

bool
prison_allow(struct ucred *cred __unused, unsigned flag __unused)
{

	return (true);
}

bool
prison_check_nfsd(struct ucred *cred __unused)
{

	return (false);
}

bool
prison_isalive(const struct prison *pr __unused)
{

	return (true);
}

void
prison_add_vfs(struct vfsconf *vfsp __unused)
{
}
