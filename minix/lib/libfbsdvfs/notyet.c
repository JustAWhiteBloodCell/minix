/*
 * libfbsdvfs: the interfaces of the FreeBSD kernel that a file system of
 * MINIX-CS does not use, but that the FreeBSD files refer to.
 *
 * - VM: a vnode has no VM object (bio.c), thus no page of a file is in the
 *   VM system of FreeBSD.
 * - The system calls, sysctl(2), NFS, kqueue(2), inotify(2), jails and the
 *   kernel linker of FreeBSD.
 * - Locks of files: VFS of MINIX-CS has them.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/buf.h>
#include <sys/capsicum.h>
#include <sys/devctl.h>
#include <sys/event.h>
#include <sys/fail.h>
#include <sys/fcntl.h>
#include <sys/file.h>
#include <sys/filedesc.h>
#include <sys/inotify.h>
#include <sys/kernel.h>
#include <sys/libkern.h>
#include <sys/linker.h>
#include <sys/lock.h>
#include <sys/lockf.h>
#include <sys/malloc.h>
#include <sys/mman.h>
#include <sys/mount.h>
#include <sys/namei.h>
#include <sys/proc.h>
#include <sys/rwlock.h>
#include <sys/sbuf.h>
#include <sys/stdarg.h>
#include <sys/syscallsubr.h>
#include <sys/sysctl.h>
#include <sys/uio.h>
#include <sys/unpcb.h>
#include <sys/user.h>
#include <sys/vnode.h>
#include <sys/watchdog.h>

#include <vm/vm.h>
#include <vm/pmap.h>
#include <vm/vm_extern.h>
#include <vm/vm_object.h>
#include <vm/vm_page.h>
#include <vm/vm_pager.h>
#include <vm/vnode_pager.h>

MALLOC_DEFINE(M_IOV, "iov", "large iov's");
MALLOC_DEFINE(M_GEOM, "GEOM", "Geom data structures");

/* A function that no code of this process calls. */
#define UNUSED_FUNCTION(name)						\
	panic("libfbsdvfs: %s() is not available", name)

/*
 * VM.
 */
int
vnode_create_vobject(struct vnode *vp __unused, off_t size __unused,
    struct thread *td __unused)
{

	return (0);
}

void
vnode_destroy_vobject(struct vnode *vp __unused)
{
}

void
vnode_pager_setsize(struct vnode *vp __unused, vm_ooffset_t nsize __unused)
{
}

void
vnode_pager_clean_async(struct vnode *vp __unused)
{
}

void
vnode_pager_clean_sync(struct vnode *vp __unused)
{
}

int
vnode_pager_generic_getpages(struct vnode *vp __unused, vm_page_t *m __unused,
    int count __unused, int *rbehind __unused, int *rahead __unused,
    vop_getpages_iodone_t iodone __unused, void *arg __unused)
{

	return (VM_PAGER_ERROR);
}

int
vnode_pager_generic_putpages(struct vnode *vp __unused, vm_page_t *m __unused,
    int count __unused, int flags __unused, int *rtvals __unused)
{

	return (VM_PAGER_ERROR);
}

int
vfs_bio_getpages(struct vnode *vp __unused, struct vm_page **ma __unused,
    int count __unused, int *rbehind __unused, int *rahead __unused,
    vbg_get_lblkno_t get_lblkno __unused,
    vbg_get_blksize_t get_blksize __unused)
{

	return (VM_PAGER_ERROR);
}

void
vm_object_pip_add(vm_object_t object __unused, short i __unused)
{

	UNUSED_FUNCTION(__func__);
}

void
vm_object_pip_wakeup(vm_object_t object __unused)
{

	UNUSED_FUNCTION(__func__);
}

void
vm_object_pip_wait_unlocked(vm_object_t object __unused,
    const char *waitid __unused)
{

	UNUSED_FUNCTION(__func__);
}

bool
vm_object_mightbedirty(vm_object_t object __unused)
{

	return (false);
}

void
vm_object_page_noreuse(vm_object_t object __unused,
    vm_pindex_t start __unused, vm_pindex_t end __unused)
{

	UNUSED_FUNCTION(__func__);
}

vm_page_t
vm_page_grab_unlocked(vm_object_t object __unused, vm_pindex_t pindex __unused,
    int allocflags __unused)
{

	return (NULL);
}

void
vm_page_sunbusy(vm_page_t m __unused)
{

	UNUSED_FUNCTION(__func__);
}

void
vm_page_unhold_pages(vm_page_t *ma __unused, int count __unused)
{

	UNUSED_FUNCTION(__func__);
}

int
vm_mmap_vnode(struct thread *td __unused, vm_size_t objsize __unused,
    vm_prot_t prot __unused, vm_prot_t *maxprotp __unused,
    int *flagsp __unused, struct vnode *vp __unused,
    vm_ooffset_t *foffp __unused, vm_object_t *objp __unused,
    boolean_t *writecounted __unused)
{

	return (ENODEV);
}

void
pmap_copy_pages(vm_page_t ma[] __unused, vm_offset_t a_offset __unused,
    vm_page_t mb[] __unused, vm_offset_t b_offset __unused,
    int xfersize __unused)
{

	UNUSED_FUNCTION(__func__);
}

int
uiomove_fromphys(struct vm_page *ma[] __unused, vm_offset_t offset __unused,
    int n __unused, struct uio *uio __unused)
{

	return (EFAULT);
}

int
fubyte(volatile const void *base __unused)
{

	return (-1);
}

/*
 * System calls and files.
 */
const cap_rights_t cap_fcntl_rights = CAP_RIGHTS_INITIALIZER(CAP_FCNTL);

int
getvnode(struct thread *td __unused, int fd __unused,
    const cap_rights_t *rightsp __unused, struct file **fpp __unused)
{

	return (EBADF);
}

int
kern_funlinkat(struct thread *td __unused, int dfd __unused,
    const char *path __unused, int fd __unused, enum uio_seg pathseg __unused,
    int flag __unused, ino_t oldinum __unused)
{

	return (EOPNOTSUPP);
}

int
change_dir(struct vnode *vp __unused, struct thread *td __unused)
{

	return (EOPNOTSUPP);
}

struct pwd *
pwd_hold(struct thread *td __unused)
{

	return (NULL);
}

void
pwd_drop(struct pwd *pwd __unused)
{
}

void
pwd_chdir(struct thread *td __unused, struct vnode *vp __unused)
{
}

void
filecaps_free(struct filecaps *fcaps __unused)
{
}

int
setfmode(struct thread *td __unused, struct ucred *cred __unused,
    struct vnode *vp __unused, int mode __unused)
{

	return (EOPNOTSUPP);
}

int
setfown(struct thread *td __unused, struct ucred *cred __unused,
    struct vnode *vp __unused, uid_t uid __unused, gid_t gid __unused)
{

	return (EOPNOTSUPP);
}

int
vn_sendfile(struct file *fp __unused, int sockfd __unused,
    struct uio *hdr_uio __unused, struct uio *trl_uio __unused,
    off_t offset __unused, size_t nbytes __unused, off_t *sent __unused,
    int flags __unused, struct thread *td __unused)
{

	return (EOPNOTSUPP);
}

int
copyinuio(const struct iovec *iovp __unused, u_int iovcnt __unused,
    struct uio **uiop __unused)
{

	return (EFAULT);
}

int
vntype_to_kinfo(int vtype __unused)
{

	return (0);
}

/*
 * Locks of files (VOP_ADVLOCK(9)).
 */
int
lf_advlock(struct vop_advlock_args *ap __unused,
    struct lockf **statep __unused, u_quad_t size __unused)
{

	return (EOPNOTSUPP);
}

int
lf_advlockasync(struct vop_advlockasync_args *ap __unused,
    struct lockf **statep __unused, u_quad_t size __unused)
{

	return (EOPNOTSUPP);
}

void
lf_purgelocks(struct vnode *vp __unused, struct lockf **statep __unused)
{
}

int
vfs_report_lockf(struct mount *mp __unused, struct sbuf *sb __unused)
{

	return (0);
}

/*
 * NFS exports.
 */
int
vfs_export(struct mount *mp __unused, struct export_args *argp __unused,
    bool do_exjail __unused)
{

	return (EOPNOTSUPP);
}

void
vfs_free_addrlist(struct netexport *nep __unused)
{
}

int
vfs_setpublicfs(struct mount *mp __unused, struct netexport *nep __unused,
    struct export_args *argp __unused)
{

	return (EOPNOTSUPP);
}

int
vfs_stdcheckexp(struct mount *mp __unused, struct sockaddr *nam __unused,
    uint64_t *extflagsp __unused, struct ucred **credanonp __unused,
    int *numsecflavors __unused, int *secflavors __unused)
{

	return (EACCES);
}

/*
 * Events: kqueue(2), inotify(2), devctl(4), the watchdog, fail points.
 */
void
knlist_cleardel(struct knlist *knl __unused, struct thread *td __unused,
    int islocked __unused, int killkn __unused)
{
}

void
knlist_destroy(struct knlist *knl __unused)
{
}

void
vn_inotify(struct vnode *vp __unused, struct vnode *dvp __unused,
    struct componentname *cnp __unused, int event __unused,
    uint32_t cookie __unused)
{
}

int
vn_inotify_add_watch(struct vnode *vp __unused,
    struct inotify_softc *sc __unused, uint32_t mask __unused,
    uint32_t *wdp __unused, struct thread *td __unused)
{

	return (EOPNOTSUPP);
}

void
vn_inotify_revoke(struct vnode *vp __unused)
{
}

void
devctl_safe_quote_sb(struct sbuf *sb, const char *src)
{

	sbuf_cat(sb, src);
}

int
wdog_kern_pat(u_int utim __unused)
{

	return (0);
}

enum fail_point_return_code
fail_point_eval_nontrivial(struct fail_point *fp __unused, int *ret __unused)
{

	return (FAIL_POINT_RC_CONTINUE);
}

int
fail_point_sysctl(SYSCTL_HANDLER_ARGS)
{

	return (EOPNOTSUPP);
}

int
fail_point_sysctl_status(SYSCTL_HANDLER_ARGS)
{

	return (EOPNOTSUPP);
}

/*
 * The kernel linker: the file systems are in the program.
 */
int
kern_kldload(struct thread *td __unused, const char *file __unused,
    int *fileid __unused)
{

	return (ENOENT);
}

int
kern_kldunload(struct thread *td __unused, int fileid __unused,
    int flags __unused)
{

	return (EBUSY);
}

/*
 * FIFOs and local sockets: VFS and its servers have their data. A FIFO in
 * the file system is only an inode.
 */
struct vop_vector fifo_specops = {
	.vop_default =	&default_vnodeops,
};
VFS_VOP_VECTOR_REGISTER(fifo_specops);

int
fifo_printinfo(struct vnode *vp __unused)
{

	return (0);
}

void
vfs_unp_reclaim(struct vnode *vp __unused)
{
}
