/*
 * The parts of the FreeBSD kernel that ZFS refers to and that libfbsdkpi and
 * libfbsdvfs do not have.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/acl.h>
#include <sys/buf.h>
#include <sys/conf.h>
#include <sys/eventhandler.h>
#include <sys/jail.h>
#include <sys/kernel.h>
#include <sys/malloc.h>
#include <sys/mbuf.h>
#include <sys/mount.h>
#include <sys/mutex.h>
#include <sys/osd.h>
#include <sys/proc.h>
#include <sys/signalvar.h>
#include <sys/sysctl.h>
#include <sys/vnode.h>

#include <vm/vm.h>
#include <vm/pmap.h>
#include <vm/vm_extern.h>
#include <vm/vm_object.h>
#include <vm/vm_page.h>
#include <vm/vnode_pager.h>

#include <fbsdkpi.h>
#include "vfsshim.h"
#include "zfs_host.h"

extern uint64_t zfs_arc_max;

/* A function that no code of this process calls. */
#define UNUSED_FUNCTION(name)						\
	panic("zfs: %s() is not available", name)

/* The names of the system, in the history of a pool. */
const char ostype[] = "MINIX";
const int osreldate = __FreeBSD_version;

SYSCTL_NODE(_debug, OID_AUTO, sizeof, CTLFLAG_RD, 0, "sizes of structures");

/* 0: a user can make a link to the file of a different user. */
int hardlink_check_uid = 0;

/* There is no root file system that waits for the pools. */
struct root_hold_token *
root_mount_hold(const char *identifier __unused)
{

	return (NULL);
}

void
root_mount_rel(struct root_hold_token *h __unused)
{
}

/* A signal of the program does not stop a request. */
int
cursig(struct thread *td __unused)
{

	return (0);
}

/* Free the data that ZFS has for each thread (tsd_set()), in the thread. */
static void
thread_data_free(void *arg __unused, struct thread *td)
{

	osd_thread_exit(td);
}
EVENTHANDLER_DEFINE(thread_dtor, thread_data_free, NULL, EVENTHANDLER_PRI_ANY);

/*
 * A request of /dev/zfs runs with the privileges of the user of the program.
 * ZFS examines them: a user can have the permission for some operations
 * ("zfs allow").
 */
static void
request_cred(int user)
{
	struct thread *td = curthread;
	struct ucred *cr;
	uid_t uid;
	gid_t gid;
	int ngroups = CRED_SMALLGROUPS_NB;

	if (user == -1) {
		cr = td->td_ucred;
		td->td_ucred = &fbsdvfs_root_cred;
		crfree(cr);
		return;
	}
	cr = fbsdvfs_crget(UID_NOBODY, GID_NOBODY);
	cr->cr_flags |= FBSDVFS_CRED_USER;
	if (zfs_host_user(user, &uid, &gid, cr->cr_groups, &ngroups) == 0) {
		cr->cr_uid = cr->cr_ruid = cr->cr_svuid = uid;
		cr->cr_gid = cr->cr_rgid = cr->cr_svgid = gid;
		cr->cr_ngroups = ngroups;
	}
	td->td_ucred = cr;
}

static void
request_cred_init(void *arg __unused)
{

	fbsdkpi_cdev_cred(request_cred);
}
SYSINIT(zfs_request_cred, SI_SUB_DRIVERS, SI_ORDER_ANY, request_cred_init, NULL);

/* Clear memory that has a secret. The compiler does not remove this call. */
void
explicit_bzero(void *buf, size_t len)
{

	bzero(buf, len);
	__asm __volatile("" : : "r" (buf) : "memory");
}

MALLOC_DEFINE(M_ACL, "acl", "Access Control Lists");

struct acl *
acl_alloc(int flags)
{
	struct acl *acl;

	if ((acl = malloc(sizeof(*acl), M_ACL, flags)) != NULL)
		acl->acl_maxcnt = ACL_MAX_ENTRIES;
	return (acl);
}

void
acl_free(struct acl *acl)
{

	free(acl, M_ACL);
}

/* XDR reads and writes only plain memory, not the buffers of the network. */
u_int
m_length(struct mbuf *m __unused, struct mbuf **last __unused)
{

	UNUSED_FUNCTION(__func__);
}

void
m_copydata(const struct mbuf *m __unused, int off __unused, int len __unused,
    caddr_t cp __unused)
{

	UNUSED_FUNCTION(__func__);
}

/*
 * Names: there is no cache (namecache.c of libfbsdvfs).
 */
void
cache_purgevfs(struct mount *mp __unused)
{
}

/* NULL: the caller does not keep the target of the link. */
char *
cache_symlink_alloc(size_t size __unused, int flags __unused)
{

	return (NULL);
}

void
cache_symlink_free(char *string __unused, size_t size __unused)
{
}

int
cache_symlink_resolve(struct cache_fpl *fpl __unused,
    const char *string __unused, size_t len __unused)
{

	UNUSED_FUNCTION(__func__);
}

/*
 * Jails: there is only prison0, of libfbsdvfs.
 */
MALLOC_DEFINE(M_PRISON, "prison", "Prison structures");
struct prisonlist allprison = TAILQ_HEAD_INITIALIZER(allprison);

SYSCTL_NODE(_security, OID_AUTO, jail, CTLFLAG_RW, 0, "Jails");
SYSCTL_NODE(_security_jail, OID_AUTO, param, CTLFLAG_RW, 0, "Jail parameters");

static void
prison_init(void *arg __unused)
{

	mtx_init(&prison0.pr_mtx, "jail mutex", NULL, MTX_DEF | MTX_DUPOK);
	TAILQ_INSERT_TAIL(&allprison, &prison0, pr_list);
}
SYSINIT(zfs_prison, SI_SUB_INTRINSIC, SI_ORDER_ANY, prison_init, NULL);

void
zfs_set_hostid(unsigned long hostid)
{

	prison0.pr_hostid = hostid;
}

/*
 * The ARC gets at most 1/8 of the memory by default, as the buffer cache of
 * UFS (libfbsdvfs/bio.c). FreeBSD gives it 5/8: there the page daemon takes
 * memory back from the ARC before a program waits for a page. MINIX-CS has
 * no page daemon: a page fault fails when VM has no free page. The tunable
 * zfs_arc_max of the module sets a different limit. physmem is the memory
 * that ZFS uses for its limits (arc_all_memory()).
 */
static void
arc_max_init(void *arg __unused)
{

	/* ZFS ignores a limit below 64 MB (MIN_ARC_MAX). */
	if (zfs_arc_max == 0)
		zfs_arc_max = MAX(ptoa((uint64_t)physmem) / 8, 64 << 20);
}
SYSINIT(zfs_arc_max, SI_SUB_VM_CONF, SI_ORDER_ANY, arc_max_init, NULL);

/* Give the jail with its lock. */
struct prison *
prison_find(int prid)
{

	if (prid != prison0.pr_id)
		return (NULL);
	mtx_lock(&prison0.pr_mtx);
	return (&prison0);
}

void
prison_hold_locked(struct prison *pr __unused)
{
}

void
prison_free_locked(struct prison *pr)
{

	mtx_unlock(&pr->pr_mtx);
}

int
sysctl_jail_param(SYSCTL_HANDLER_ARGS)
{

	(void)oidp, (void)arg1, (void)arg2, (void)req;
	return (0);
}

/*
 * Pages: a vnode has no VM object, thus ZFS sees no page of a file.
 * mapcache.c of libfbsdvfs gives the pages of mapped files to VM.
 */
vm_page_t bogus_page;

/*
 * zfs_ioctl_os.c calculates the most memory of the result of an ioctl from
 * this number of pages: 256 MB / 4.
 */
u_long vm_page_max_user_wired = 256 * 1024 * 1024 / PAGE_SIZE;

void
vnode_pager_purge_range(struct vnode *vp __unused, vm_ooffset_t start __unused,
    vm_ooffset_t end __unused)
{
}

boolean_t
vm_object_page_clean(vm_object_t object __unused, vm_ooffset_t start __unused,
    vm_ooffset_t end __unused, int flags __unused)
{

	UNUSED_FUNCTION(__func__);
}

void
vm_object_pip_wakeupn(vm_object_t object __unused, short i __unused)
{

	UNUSED_FUNCTION(__func__);
}

void
(vm_page_activate)(vm_page_t m __unused)
{

	UNUSED_FUNCTION(__func__);
}

int
vm_page_busy_tryupgrade(vm_page_t m __unused)
{

	UNUSED_FUNCTION(__func__);
}

void
vm_page_clear_dirty(vm_page_t m __unused, int base __unused, int size __unused)
{

	UNUSED_FUNCTION(__func__);
}

void
vm_page_deactivate(vm_page_t m __unused)
{

	UNUSED_FUNCTION(__func__);
}

void
vm_page_deactivate_noreuse(vm_page_t m __unused)
{

	UNUSED_FUNCTION(__func__);
}

int
vm_page_grab_pages(vm_object_t object __unused, vm_pindex_t pindex __unused,
    int flags __unused, vm_page_t *ma __unused, int count __unused)
{

	UNUSED_FUNCTION(__func__);
}

int
vm_page_grab_valid_unlocked(vm_page_t *mp __unused, vm_object_t object __unused,
    vm_pindex_t pindex __unused, int flags __unused)
{

	UNUSED_FUNCTION(__func__);
}

void
vm_page_zero_invalid(vm_page_t m __unused, boolean_t setvalid __unused)
{

	UNUSED_FUNCTION(__func__);
}

void
pmap_remove_write(vm_page_t m __unused)
{

	UNUSED_FUNCTION(__func__);
}

void
zfs_service_stop(void)
{

	EVENTHANDLER_INVOKE(shutdown_post_sync, 0);
}
