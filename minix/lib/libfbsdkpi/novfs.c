/*
 * The vnode functions for a program without libfbsdvfs: a device has a vnode
 * that has only a reference count (cdev.c). LinuxKPI refers to the other
 * functions; a call of them stops the process with a panic.
 *
 * libfbsdvfs has the FreeBSD VFS, which defines all these symbols. The
 * linker takes this file from the library only if the program does not have
 * them, thus the file has no other symbols.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/event.h>
#include <sys/refcount.h>
#include <sys/user.h>
#include <sys/vnode.h>

struct vnodeop_desc vop_stat_desc = {
	.vdesc_name = __DECONST(char *, "vop_stat")
};
struct vnodeop_desc vop_unlock_desc = {
	.vdesc_name = __DECONST(char *, "vop_unlock")
};

/* The vnode goes with its device. */
void
vref(struct vnode *vp)
{

	refcount_acquire(&vp->v_usecount);
}

void
vrele(struct vnode *vp)
{

	refcount_release(&vp->v_usecount);
}

int
_vn_lock(struct vnode *vp __unused, int flags __unused,
    const char *file __unused, int line __unused)
{

	panic("%s: the program has no libfbsdvfs", __func__);
}

int
VOP_STAT_APV(const struct vop_vector *vop __unused,
    struct vop_stat_args *a __unused)
{

	panic("%s: the program has no libfbsdvfs", __func__);
}

int
VOP_UNLOCK_APV(const struct vop_vector *vop __unused,
    struct vop_unlock_args *a __unused)
{

	panic("%s: the program has no libfbsdvfs", __func__);
}

/* The FreeBSD headers declare it only in the files that use it. */
int	vn_fill_kinfo_vnode(struct vnode *vp, struct kinfo_file *kif);

int
vn_fill_kinfo_vnode(struct vnode *vp __unused, struct kinfo_file *kif __unused)
{

	panic("%s: the program has no libfbsdvfs", __func__);
}
