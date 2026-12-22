/*
 * libfbsdvfs: the disk of the file system.
 *
 * This file takes the place of GEOM: it gives the functions of geom(4) that
 * a file system uses. The process has one disk, the block device of the
 * mount. The host part does the transfers (fbsdvfs_host_disk_rw()).
 *
 * A thread that waits for an I/O (a buffer without B_ASYNC) does the
 * transfer itself. Other I/O goes to a queue in the order of the disk
 * addresses. The I/O threads take requests from the queue and join the
 * requests that are together on the disk into one transfer.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/bio.h>
#include <sys/buf.h>
#include <sys/conf.h>
#include <sys/kernel.h>
#include <sys/kthread.h>
#include <sys/lock.h>
#include <sys/malloc.h>
#include <sys/mount.h>
#include <sys/mutex.h>
#include <sys/proc.h>
#include <sys/sx.h>
#include <sys/tree.h>
#include <sys/vnode.h>

#include <geom/geom.h>
#include <geom/geom_vfs.h>

#include "fbsdvfs_host.h"
#include "vfsshim.h"

#define IO_THREADS	4
#define IO_MAXVEC	FBSDVFS_IOV_MAX	/* buffers in one transfer */
#define IO_MAXBYTES	(256 * 1024)	/* bytes in one transfer */

struct sx topology_lock;
SX_SYSINIT(fbsdvfs_topology, &topology_lock, "topology");

RB_HEAD(io_tree, fbsdvfs_buf);

static struct mtx io_lock;
static struct io_tree io_queue = RB_INITIALIZER(&io_queue);
static int io_idle;			/* threads that wait for work */
static off_t io_hand;			/* the place of the last transfer */

static struct buf_ops g_vfs_buf_ops = {
	.bop_name =	"GEOM_VFS",
	.bop_write =	bufwrite,
	.bop_strategy =	g_vfs_strategy,
	.bop_sync =	bufsync,
	.bop_bdflush =	NULL,		/* set in io_start() */
};
struct buf_ops *g_vfs_bufops = &g_vfs_buf_ops;

static int
io_cmp(const struct fbsdvfs_buf *a, const struct fbsdvfs_buf *b)
{

	if (a->buf.b_iooffset != b->buf.b_iooffset)
		return (a->buf.b_iooffset < b->buf.b_iooffset ? -1 : 1);
	return (a < b ? -1 : a > b);
}
RB_GENERATE_STATIC(io_tree, fbsdvfs_buf, io_link, io_cmp);

/* The transfer of a buffer ended with an error, or with 0. */
static void
io_done(struct buf *bp, int error)
{
	struct g_provider *pp;
	struct g_consumer *cp = XBUF(bp)->io_bo->bo_private;

	pp = cp->provider;
	if (error != 0) {
		printf("%s: %s at offset %jd, length %ld: error %d\n",
		    pp->name, bp->b_iocmd == BIO_READ ? "read" : "write",
		    (intmax_t)bp->b_iooffset, bp->b_bcount, error);
		if ((bp->b_xflags & BX_CVTENXIO) != 0 && pp->error == 0) {
			printf("%s: all errors become ENXIO\n", pp->name);
			pp->error = ENXIO;
		}
		if (pp->error != 0)
			error = pp->error;
		bp->b_ioflags |= BIO_ERROR;
		bp->b_error = error;
		bp->b_resid = bp->b_bcount;
	} else
		bp->b_resid = 0;
	bufdone(bp);
}

/* Do one transfer for buffers that are together on the disk. */
static void
io_transfer(struct fbsdvfs_buf **xbps, int n)
{
	struct fbsdvfs_iov iov[IO_MAXVEC];
	struct buf *bp = &xbps[0]->buf;
	struct g_consumer *cp = xbps[0]->io_bo->bo_private;
	long done;
	int error, i;

	if (cp->provider->error != 0) {
		for (i = 0; i < n; i++)
			io_done(&xbps[i]->buf, cp->provider->error);
		return;
	}
	if (bp->b_iocmd != BIO_READ && bp->b_iocmd != BIO_WRITE) {
		error = bp->b_iocmd == BIO_FLUSH ? fbsdvfs_host_disk_flush() :
		    bp->b_iocmd == BIO_SPEEDUP ? 0 : EOPNOTSUPP;
		io_done(bp, error);
		return;
	}
	for (i = 0; i < n; i++) {
		iov[i].base = xbps[i]->buf.b_data;
		iov[i].len = xbps[i]->buf.b_bcount;
	}
	done = fbsdvfs_host_disk_rw(bp->b_iocmd == BIO_WRITE,
	    bp->b_iooffset, iov, n, &error);
	/* The buffers after the place of the error have the error. */
	for (i = 0; i < n; i++) {
		bp = &xbps[i]->buf;
		done -= bp->b_bcount;
		io_done(bp, done >= 0 ? 0 : error);
	}
}

/* Can the request 'b' be in one transfer with 'a', directly after it? */
static bool
io_joins(const struct buf *a, const struct buf *b)
{

	return (a->b_iocmd == b->b_iocmd &&
	    (a->b_iocmd == BIO_READ || a->b_iocmd == BIO_WRITE) &&
	    a->b_iooffset + a->b_bcount == b->b_iooffset);
}

static void
io_enqueue(struct fbsdvfs_buf *xbp)
{

	mtx_lock(&io_lock);
	RB_INSERT(io_tree, &io_queue, xbp);
	if (io_idle > 0)
		wakeup_one(&io_queue);
	mtx_unlock(&io_lock);
}

static void
io_thread(void *arg __unused)
{
	struct fbsdvfs_buf *xbps[IO_MAXVEC], *xbp, *next;
	struct fbsdvfs_buf *key;
	long bytes;
	int n;

	key = malloc(sizeof(*key), M_TEMP, M_WAITOK | M_ZERO);
	curthread->td_pflags |= TDP_NORUNNINGBUF;
	mtx_lock(&io_lock);
	for (;;) {
		while (RB_EMPTY(&io_queue)) {
			io_idle++;
			msleep(&io_queue, &io_lock, PRIBIO, "-", 0);
			io_idle--;
		}
		/* Go up through the addresses, then start again. */
		key->buf.b_iooffset = io_hand;
		xbp = RB_NFIND(io_tree, &io_queue, key);
		if (xbp == NULL)
			xbp = RB_MIN(io_tree, &io_queue);
		n = 0;
		bytes = 0;
		for (;;) {
			next = RB_NEXT(io_tree, &io_queue, xbp);
			RB_REMOVE(io_tree, &io_queue, xbp);
			xbps[n++] = xbp;
			bytes += xbp->buf.b_bcount;
			io_hand = xbp->buf.b_iooffset + xbp->buf.b_bcount;
			if (next == NULL || n == IO_MAXVEC ||
			    bytes + next->buf.b_bcount > IO_MAXBYTES ||
			    !io_joins(&xbp->buf, &next->buf))
				break;
			xbp = next;
		}
		mtx_unlock(&io_lock);
		io_transfer(xbps, n);
		mtx_lock(&io_lock);
	}
}

static void
io_start(void *arg __unused)
{
	int i;

	g_vfs_buf_ops.bop_bdflush = buf_ops_bio.bop_bdflush;
	mtx_init(&io_lock, "disk queue", NULL, MTX_DEF);
	for (i = 0; i < IO_THREADS; i++)
		if (kthread_add(io_thread, NULL, NULL, NULL, 0, 0, "io%d",
		    i) != 0)
			panic("fbsdvfs: no thread for the disk queue");
}
SYSINIT(fbsdvfs_io, SI_SUB_KTHREAD_BUF, SI_ORDER_ANY, io_start, NULL);

/*
 * Batches (vfsshim.h).
 */
void
fbsdvfs_plug_init(struct fbsdvfs_plug *plug)
{

	STAILQ_INIT(&plug->reqs);
}

void
fbsdvfs_plug_queue(struct fbsdvfs_plug *plug)
{
	struct fbsdvfs_buf *xbp;

	while ((xbp = STAILQ_FIRST(&plug->reqs)) != NULL) {
		STAILQ_REMOVE_HEAD(&plug->reqs, plug_link);
		io_enqueue(xbp);
	}
}

void
fbsdvfs_plug_run(struct fbsdvfs_plug *plug)
{
	struct fbsdvfs_buf *xbps[IO_MAXVEC], *xbp;
	int n = 0;

	while ((xbp = STAILQ_FIRST(&plug->reqs)) != NULL && n < IO_MAXVEC &&
	    (n == 0 || io_joins(&xbps[n - 1]->buf, &xbp->buf))) {
		STAILQ_REMOVE_HEAD(&plug->reqs, plug_link);
		xbps[n++] = xbp;
	}
	fbsdvfs_plug_queue(plug);
	if (n > 0)
		io_transfer(xbps, n);
}

void
g_vfs_strategy(struct bufobj *bo, struct buf *bp)
{
	struct fbsdvfs_buf *xbp = XBUF(bp);
	struct fbsdvfs_plug *plug = xbp->plug;

	xbp->io_bo = bo;
	xbp->plug = NULL;
	bp->b_flags &= ~B_BARRIER;
	if (plug != NULL)
		STAILQ_INSERT_TAIL(&plug->reqs, xbp, plug_link);
	else if (bp->b_flags & B_ASYNC)
		io_enqueue(xbp);
	else
		io_transfer(&xbp, 1);
}

/*
 * Open and close.
 */
int
g_vfs_open(struct vnode *vp, struct g_consumer **cpp,
    const char *fsname __unused, int wr)
{
	struct g_provider *pp;
	struct g_consumer *cp;
	struct bufobj *bo = &vp->v_bufobj;
	unsigned long long size;
	unsigned int secsize;
	int error;

	g_topology_assert();
	*cpp = NULL;
	if (bo->bo_private != vp)
		return (EBUSY);
	if ((error = fbsdvfs_host_disk_info(&size, &secsize)) != 0)
		return (error);
	if (size == 0)
		return (ENXIO);
	pp = g_malloc(sizeof(*pp), M_WAITOK | M_ZERO);
	pp->name = __DECONST(char *, devtoname(vp->v_rdev));
	pp->mediasize = size;
	pp->sectorsize = secsize;
	cp = g_malloc(sizeof(*cp), M_WAITOK | M_ZERO);
	cp->provider = pp;
	cp->private = vp;
	if ((error = g_access(cp, 1, wr, wr)) != 0) {
		g_free(cp);
		g_free(pp);
		return (error);
	}
	bo->bo_ops = g_vfs_bufops;
	bo->bo_private = cp;
	bo->bo_bsize = secsize;
	*cpp = cp;
	return (0);
}

void
g_vfs_close(struct g_consumer *cp)
{
	struct vnode *vp = cp->private;

	g_topology_assert();
	bufobj_invalbuf(&vp->v_bufobj, V_SAVE, 0, 0);
	vp->v_bufobj.bo_private = vp;
	g_free(cp->provider);
	g_free(cp);
}

void
g_vfs_close_unlocked(struct g_consumer *cp)
{

	g_topology_lock();
	g_vfs_close(cp);
	g_topology_unlock();
}

/* The host part opened the disk with the access of the mount. */
int
g_access(struct g_consumer *cp, int dcr, int dcw, int dce)
{

	if (cp->acw + dcw > 0 && !fbsdvfs_host_disk_writable())
		return (EROFS);
	cp->acr += dcr;
	cp->acw += dcw;
	cp->ace += dce;
	return (0);
}

/* The disk has no attributes: it cannot delete blocks. */
int
g_io_getattr(const char *attr __unused, struct g_consumer *cp __unused,
    int *len __unused, void *ptr __unused)
{

	return (ENOIOCTL);
}
