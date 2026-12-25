/*
 * libfbsdvfs: the buffer cache (buf(9)).
 *
 * This file gives the functions of sys/kern/vfs_bio.c and
 * sys/kern/vfs_cluster.c. FreeBSD keeps the data of a buffer in the pages
 * of a VM object. Here a buffer has its own memory, thus:
 * - no buffer has B_VMIO, and v_object of a vnode is always NULL;
 * - B_CACHE tells that all the data of the buffer is valid. Only an I/O
 *   that ended or a write (bwrite(), bdwrite()) sets it.
 *
 * Locks. The lock of a buffer (b_lock) protects its data and most of its
 * fields. The lock of a buffer object protects its lists of buffers. A
 * buffer that no thread uses is on the clean queue or on the dirty queue of
 * one of BQ_SHARDS shards. A shard has its own lock, thus threads that use
 * different buffers do not wait for each other. A thread takes the lock of
 * a shard after the lock of a buffer; it only tries the lock of a buffer
 * when it holds the lock of a shard.
 *
 * A buffer header stays a buffer header until the end of the process,
 * because a thread can wait for the lock of a buffer that gets a different
 * identity.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/bio.h>
#include <sys/buf.h>
#include <sys/eventhandler.h>
#include <sys/kernel.h>
#include <sys/kthread.h>
#include <sys/limits.h>
#include <sys/lock.h>
#include <sys/malloc.h>
#include <sys/mount.h>
#include <sys/mutex.h>
#include <sys/pctrie.h>
#include <sys/proc.h>
#include <sys/resourcevar.h>
#include <sys/rwlock.h>
#include <sys/tree.h>
#include <sys/vnode.h>

#include "fbsdvfs_host.h"
#include "vfsshim.h"

static MALLOC_DEFINE(M_BIOBUF, "biobuf", "buffer headers");

#define BQ_SHARDS	16		/* a power of 2 */
#define QUEUE_NONE	0
#define QUEUE_CLEAN	1
#define QUEUE_DIRTY	2
#define NQUEUES		3

struct bq_shard {
	struct mtx	lock;
	TAILQ_HEAD(, buf) queue[NQUEUES];
} __aligned(CACHE_LINE_SIZE);

static struct bq_shard bq_shards[BQ_SHARDS];

/* The headers that have no identity and no memory. */
static struct mtx free_lock;
static TAILQ_HEAD(, buf) free_bufs = TAILQ_HEAD_INITIALIZER(free_bufs);
static u_int next_shard;

/*
 * The memory of the buffers. The size of a block is a power of 2, from a
 * page to maxbcachebuf. A class keeps some free blocks, because a new block
 * costs a call to VM.
 */
#define DATA_CLASSES	(17 - PAGE_SHIFT + 1)
#define DATA_KEEP	(4 * 1024 * 1024)	/* bytes in each class */

struct data_free {
	struct data_free *next;
};

static struct data_class {
	struct mtx	 lock;
	struct data_free *head;
	int		 count;
} data_classes[DATA_CLASSES];

int	maxbcachebuf = 1 << 17;
int	nbuf;
long	hibufspace;
u_long	maxswzone, maxbcache;
u_long	maxphys = 256 * 1024;		/* the largest transfer */
int	dirtybufthresh;
int	bdwriteskip, dirtybufferflushes, altbufferflushes;
caddr_t	unmapped_buf;
struct bio_ops bioops;

static long bufspace;			/* the memory of the buffers */
static long dirtyspace;			/* the memory of the dirty buffers */
static long lodirtyspace, hidirtyspace, severedirtyspace;
static long runningbufspace;		/* the writes that run */
static long lorunningspace, hirunningspace;

static struct mtx bd_lock;		/* the states of the waits below */
static int bd_request;			/* there is work for the daemon */
static int bd_dirtywait;		/* threads wait in bwillwrite() */
static int bd_runwait;			/* waitrunningbufspace() */
static struct proc *bufdaemonproc;
static struct thread *bufdaemontd;

struct buf_ops buf_ops_bio = {
	.bop_name =	"buf_ops_bio",
	.bop_write =	bufwrite,
	.bop_strategy =	bufstrategy,
	.bop_sync =	bufsync,
	.bop_bdflush =	bufbdflush,
};

static void
bufinit_sys(void *arg __unused)
{
	long mem;
	int i, q;

	for (i = 0; i < BQ_SHARDS; i++) {
		mtx_init(&bq_shards[i].lock, "bufq", NULL, MTX_DEF);
		for (q = 0; q < NQUEUES; q++)
			TAILQ_INIT(&bq_shards[i].queue[q]);
	}
	for (i = 0; i < DATA_CLASSES; i++)
		mtx_init(&data_classes[i].lock, "bufdata", NULL, MTX_DEF);
	mtx_init(&free_lock, "buffree", NULL, MTX_DEF);
	mtx_init(&bd_lock, "bufdaemon", NULL, MTX_DEF);

	/* An eighth of the memory, from 16 MB to 1 GB. */
	mem = (long)fbsdvfs_host_mem_pages() * PAGE_SIZE / 8;
	hibufspace = lmin(lmax(mem, 16L << 20), 1L << 30);
	hidirtyspace = hibufspace / 4;
	lodirtyspace = hidirtyspace / 2;
	severedirtyspace = hibufspace / 2;
	hirunningspace = lmin(hibufspace / 8, 16L << 20);
	lorunningspace = hirunningspace / 2;
	nbuf = hibufspace / (16 * 1024);
	dirtybufthresh = nbuf / 4;
	unmapped_buf = NULL;
}
SYSINIT(fbsdvfs_buf, SI_SUB_CPU, SI_ORDER_ANY, bufinit_sys, NULL);

static bool buf_evict(struct bq_shard *bq);

/*
 * Memory.
 */
static int
data_class(int size)
{

	return (size <= PAGE_SIZE ? 0 : fls(size - 1) - PAGE_SHIFT);
}

static caddr_t
data_take(int class)
{
	struct data_class *dc = &data_classes[class];
	struct data_free *df;

	mtx_lock(&dc->lock);
	if ((df = dc->head) != NULL) {
		dc->head = df->next;
		dc->count--;
	}
	mtx_unlock(&dc->lock);
	return ((caddr_t)df);
}

/* Give the free blocks of the classes other than 'keep' back to the system. */
static void
data_release(int keep)
{
	caddr_t data;
	int class;

	for (class = 0; class < DATA_CLASSES; class++)
		if (class != keep)
			while ((data = data_take(class)) != NULL)
				fbsdvfs_host_pages_free(data,
				    (unsigned long)PAGE_SIZE << class);
}

/*
 * Get a block of a class. When the free memory is low, the cache does not
 * grow: it removes a clean buffer and uses its memory, or waits for the
 * buffer daemon to clean buffers. After DATA_WAITS waits, the cache takes
 * the memory anyway, because the thread can hold the locks that the daemon
 * needs.
 */
#define DATA_WAITS	100

static caddr_t
data_alloc(int class)
{
	unsigned long size = (unsigned long)PAGE_SIZE << class;
	caddr_t data;
	int i, waits;

	for (waits = 0;; ) {
		if ((data = data_take(class)) != NULL)
			return (data);
		if ((waits >= DATA_WAITS || !fbsdvfs_host_mem_low(size)) &&
		    (data = fbsdvfs_host_pages_alloc(size)) != NULL)
			return (data);
		data_release(class);
		for (i = 0; i < BQ_SHARDS; i++)
			if (buf_evict(&bq_shards[i]))
				break;
		if (i < BQ_SHARDS)
			continue;
		if (curthread != bufdaemontd)
			bd_speedup();
		pause("bufmem", 1);
		waits++;
	}
}

static void
data_free(caddr_t data, int class)
{
	struct data_class *dc = &data_classes[class];
	struct data_free *df;

	mtx_lock(&dc->lock);
	if (dc->count < DATA_KEEP >> (PAGE_SHIFT + class)) {
		df = (struct data_free *)data;
		df->next = dc->head;
		dc->head = df;
		dc->count++;
		data = NULL;
	}
	mtx_unlock(&dc->lock);
	if (data != NULL)
		fbsdvfs_host_pages_free(data,
		    (unsigned long)PAGE_SIZE << class);
}

/*
 * Queues.
 */
static struct bq_shard *
buf_shard(struct buf *bp)
{

	return (&bq_shards[bp->b_domain]);
}

/* Put a buffer on a queue and unlock it. */
static void
binsfree(struct buf *bp, int qindex)
{
	struct bq_shard *bq = buf_shard(bp);

	BUF_ASSERT_XLOCKED(bp);
	KASSERT(bp->b_qindex == QUEUE_NONE, ("binsfree: %p on a queue", bp));
	mtx_lock(&bq->lock);
	if (bp->b_flags & B_AGE)
		TAILQ_INSERT_HEAD(&bq->queue[qindex], bp, b_freelist);
	else
		TAILQ_INSERT_TAIL(&bq->queue[qindex], bp, b_freelist);
	bp->b_flags &= ~B_AGE;
	bp->b_qindex = qindex;
	mtx_unlock(&bq->lock);
	BUF_UNLOCK(bp);
}

static void
bremfree_locked(struct bq_shard *bq, struct buf *bp)
{

	TAILQ_REMOVE(&bq->queue[bp->b_qindex], bp, b_freelist);
	bp->b_qindex = QUEUE_NONE;
}

/* Take a locked buffer from its queue. */
void
bremfree(struct buf *bp)
{
	struct bq_shard *bq = buf_shard(bp);

	BUF_ASSERT_XLOCKED(bp);
	mtx_lock(&bq->lock);
	if (bp->b_qindex != QUEUE_NONE)
		bremfree_locked(bq, bp);
	mtx_unlock(&bq->lock);
}

void
bremfreef(struct buf *bp)
{

	bremfree(bp);
}

/* Release a buffer that has no memory and no vnode. */
static void
buf_free(struct buf *bp)
{

	KASSERT(bp->b_vp == NULL, ("buf_free: %p has a vnode", bp));
	KASSERT(LIST_EMPTY(&bp->b_dep), ("buf_free: %p has b_dep", bp));
	if (bp->b_rcred != NOCRED) {
		crfree(bp->b_rcred);
		bp->b_rcred = NOCRED;
	}
	if (bp->b_wcred != NOCRED) {
		crfree(bp->b_wcred);
		bp->b_wcred = NOCRED;
	}
	BUF_UNLOCK(bp);
	mtx_lock(&free_lock);
	TAILQ_INSERT_HEAD(&free_bufs, bp, b_freelist);
	mtx_unlock(&free_lock);
}

/* Give a locked header with no identity and no memory. */
static struct buf *
buf_alloc(void)
{
	struct fbsdvfs_buf *xbp;
	struct buf *bp;

	mtx_lock(&free_lock);
	/* A thread that waits for the old identity can hold the lock. */
	TAILQ_FOREACH(bp, &free_bufs, b_freelist) {
		if (BUF_LOCK(bp, LK_EXCLUSIVE | LK_NOWAIT, NULL) == 0) {
			TAILQ_REMOVE(&free_bufs, bp, b_freelist);
			break;
		}
	}
	mtx_unlock(&free_lock);
	if (bp == NULL) {
		xbp = malloc(sizeof(*xbp), M_BIOBUF, M_WAITOK | M_ZERO);
		bp = &xbp->buf;
		BUF_LOCKINIT(bp, "bufwait");
		LIST_INIT(&bp->b_dep);
		bp->b_rcred = bp->b_wcred = NOCRED;
		bp->b_domain = atomic_fetchadd_int(&next_shard, 1) %
		    BQ_SHARDS;
		BUF_LOCK(bp, LK_EXCLUSIVE, NULL);
	}
	bp->b_flags = 0;
	bp->b_ioflags = 0;
	bp->b_xflags = 0;
	bp->b_vflags = 0;
	bp->b_vp = NULL;
	bp->b_bufobj = NULL;
	bp->b_blkno = bp->b_lblkno = 0;
	bp->b_offset = NOOFFSET;
	bp->b_iodone = NULL;
	bp->b_ckhashcalc = NULL;
	bp->b_resid = 0;
	bp->b_bcount = bp->b_bufsize = 0;
	bp->b_npages = 0;
	bp->b_dirtyoff = bp->b_dirtyend = 0;
	bp->b_kvasize = 0;
	bp->b_kvabase = bp->b_data = NULL;
	bp->b_fsprivate1 = bp->b_fsprivate2 = bp->b_fsprivate3 = NULL;
	bp->b_error = 0;
	bp->b_qindex = QUEUE_NONE;
	bp->b_runningbufspace = 0;
	XBUF(bp)->plug = NULL;
	return (bp);
}

/* Remove the oldest clean buffer of a shard from the cache. */
static bool
buf_evict(struct bq_shard *bq)
{
	struct buf *bp;

	mtx_lock(&bq->lock);
	TAILQ_FOREACH(bp, &bq->queue[QUEUE_CLEAN], b_freelist) {
		/* A buffer with a copy that a write still uses stays. */
		if ((bp->b_vflags & BV_BKGRDINPROG) != 0)
			continue;
		if (BUF_LOCK(bp, LK_EXCLUSIVE | LK_NOWAIT, NULL) == 0)
			break;
	}
	if (bp != NULL)
		bremfree_locked(bq, bp);
	mtx_unlock(&bq->lock);
	if (bp == NULL)
		return (false);
	bp->b_flags |= B_INVAL | B_RELBUF;
	brelse(bp);
	return (true);
}

/*
 * The event vm_lowmem: VM has little free memory (vm_lowmem_notify()). The
 * cache gives back its free blocks and half of its clean buffers, but keeps
 * an eighth of its limit. VM sends the event again while programs wait for
 * memory.
 */
static void
buf_lowmem(void *arg __unused, int howto __unused)
{
	long target = lmax(bufspace / 2, hibufspace / 8);
	u_int i, misses;

	data_release(-1);
	for (i = 0, misses = 0; bufspace > target && misses < BQ_SHARDS; i++)
		misses = buf_evict(&bq_shards[i % BQ_SHARDS]) ? 0 : misses + 1;
	data_release(-1);
}

static void
buf_lowmem_init(void *arg __unused)
{

	EVENTHANDLER_REGISTER(vm_lowmem, buf_lowmem, NULL,
	    EVENTHANDLER_PRI_ANY);
}
SYSINIT(buf_lowmem, SI_SUB_CONFIGURE, SI_ORDER_ANY, buf_lowmem_init, NULL);

/*
 * Make space for 'size' bytes. The limit is not exact: a thread that finds
 * no clean buffer waits a short time for the buffer daemon, and then goes
 * on. It can hold the locks that the daemon needs.
 */
static void
bufspace_reserve(int size)
{
	static u_int hand;
	int i, tries;

	for (tries = 0; bufspace + size > hibufspace && tries < 10; ) {
		for (i = 0; i < BQ_SHARDS; i++)
			if (buf_evict(&bq_shards[atomic_fetchadd_int(&hand, 1) %
			    BQ_SHARDS]))
				break;
		if (i < BQ_SHARDS)
			continue;
		if (curthread == bufdaemontd)
			break;
		bd_speedup();
		pause("bufspc", 1);
		tries++;
	}
}

/*
 * Set the size of the data of a buffer. The data up to the smaller of the
 * two sizes stays. A size of 0 releases the memory.
 */
int
allocbuf(struct buf *bp, int size)
{
	caddr_t data;
	int class, oldclass, kva;

	BUF_ASSERT_XLOCKED(bp);
	if (size > maxbcachebuf)
		panic("allocbuf: size %d", size);
	oldclass = bp->b_kvasize == 0 ? -1 : data_class(bp->b_kvasize);
	class = size == 0 ? -1 : data_class(size);
	if (class > oldclass || size == 0) {
		data = NULL;
		kva = 0;
		if (class >= 0) {
			kva = PAGE_SIZE << class;
			data = data_alloc(class);
			if (bp->b_bcount > 0)
				memcpy(data, bp->b_data, bp->b_bcount);
		}
		if (oldclass >= 0)
			data_free(bp->b_kvabase, oldclass);
		atomic_add_long(&bufspace, (long)kva - bp->b_kvasize);
		if (bp->b_flags & B_DELWRI)
			atomic_add_long(&dirtyspace,
			    (long)kva - bp->b_kvasize);
		bp->b_kvabase = bp->b_data = data;
		bp->b_kvasize = kva;
	}
	bp->b_bcount = size;
	bp->b_bufsize = roundup2(size, DEV_BSIZE);
	return (1);
}

/*
 * Look-up.
 */
struct buf *
incore(struct bufobj *bo, daddr_t blkno)
{
	struct buf *bp;

	BO_RLOCK(bo);
	bp = gbincore(bo, blkno);
	BO_RUNLOCK(bo);
	if (bp != NULL && (bp->b_flags & B_INVAL) != 0)
		bp = NULL;
	return (bp);
}

bool
inmem(struct vnode *vp, daddr_t blkno)
{

	return (incore(&vp->v_bufobj, blkno) != NULL);
}

int
getblkx(struct vnode *vp, daddr_t blkno, daddr_t dblkno, int size, int slpflag,
    int slptimeo, int flags, struct buf **bpp)
{
	struct bufobj *bo = &vp->v_bufobj;
	struct buf *bp;
	daddr_t d_blkno;
	int bsize, error;

	if (vp->v_type != VCHR)
		ASSERT_VOP_LOCKED(vp, "getblk");
	if (size > maxbcachebuf) {
		printf("getblkx: size(%d) > maxbcachebuf(%d)\n", size,
		    maxbcachebuf);
		return (EIO);
	}
loop:
	d_blkno = dblkno;
	BO_RLOCK(bo);
	bp = gbincore(bo, blkno);
	if (bp != NULL) {
		error = BUF_TIMELOCK(bp, LK_EXCLUSIVE | LK_INTERLOCK |
		    ((flags & GB_LOCK_NOWAIT) != 0 ? LK_NOWAIT :
		    LK_SLEEPFAIL), BO_LOCKPTR(bo), "getblk", slpflag,
		    slptimeo);
		/* The identity can change while the thread waits. */
		if (error == ENOLCK)
			goto loop;
		if (error != 0)
			return (error);
		/* The caller has the buffer: it knows the state. */
		if (BUF_LOCKRECURSED(bp)) {
			*bpp = bp;
			return (0);
		}
		if (bp->b_flags & B_INVAL)
			bp->b_flags &= ~B_CACHE;
		if ((bp->b_flags & B_MANAGED) == 0)
			bremfree(bp);
		if (bp->b_bcount != size) {
			if ((bp->b_flags & B_DELWRI) != 0 ||
			    !LIST_EMPTY(&bp->b_dep)) {
				bp->b_flags |= B_NOCACHE;
				bwrite(bp);
			} else {
				bp->b_flags |= B_RELBUF;
				brelse(bp);
			}
			goto loop;
		}
		/* Write the changes before the caller reads the block. */
		if ((bp->b_flags & (B_CACHE | B_DELWRI)) == B_DELWRI) {
			bp->b_flags |= B_NOCACHE;
			bwrite(bp);
			goto loop;
		}
		bp->b_flags &= ~B_DONE;
		*bpp = bp;
		return (0);
	}
	BO_RUNLOCK(bo);
	if (flags & GB_NOCREAT)
		return (EEXIST);

	if ((flags & GB_NOSPARSE) != 0 && !vn_isdisk(vp)) {
		error = VOP_BMAP(vp, blkno, NULL, &d_blkno, NULL, NULL);
		if (error != 0)
			return (error);
		if (d_blkno == -1)
			return (EJUSTRETURN);
	}
	bsize = vn_isdisk(vp) ? DEV_BSIZE : bo->bo_bsize;
	bufspace_reserve(size);
	bp = buf_alloc();
	bp->b_lblkno = blkno;
	bp->b_blkno = d_blkno;
	bp->b_offset = blkno * bsize;
	error = bgetvp(vp, bp);
	if (error != 0) {
		/* A different thread made the buffer. */
		buf_free(bp);
		goto loop;
	}
	allocbuf(bp, size);
	*bpp = bp;
	return (0);
}

struct buf *
getblk(struct vnode *vp, daddr_t blkno, int size, int slpflag, int slptimeo,
    int flags)
{
	struct buf *bp;

	if (getblkx(vp, blkno, blkno, size, slpflag, slptimeo, flags,
	    &bp) != 0)
		return (NULL);
	return (bp);
}

/* A buffer without a vnode. */
struct buf *
geteblk(int size, int flags __unused)
{
	struct buf *bp;

	bufspace_reserve(size);
	bp = buf_alloc();
	allocbuf(bp, size);
	bp->b_flags |= B_INVAL;	/* the contents go at the release */
	return (bp);
}

/*
 * A buffer for an I/O on a block that already has a buffer: it is not on
 * the lists of the vnode.
 */
void
pbgetvp(struct vnode *vp, struct buf *bp)
{

	KASSERT(bp->b_vp == NULL, ("pbgetvp: %p has a vnode", bp));
	bp->b_vp = vp;
	bp->b_flags |= B_PAGING;
	bp->b_bufobj = &vp->v_bufobj;
}

void
pbrelvp(struct buf *bp)
{

	bp->b_vp = NULL;
	bp->b_bufobj = NULL;
	bp->b_flags &= ~B_PAGING;
}

/*
 * Release.
 */
static void
bdirtyadd(struct buf *bp)
{

	if (atomic_fetchadd_long(&dirtyspace, bp->b_kvasize) +
	    bp->b_kvasize > (u_long)hidirtyspace)
		bd_speedup();
}

static void
bdirtysub(struct buf *bp)
{
	long old;

	old = atomic_fetchadd_long(&dirtyspace, -(long)bp->b_kvasize);
	if (old >= severedirtyspace &&
	    old - bp->b_kvasize < severedirtyspace) {
		mtx_lock(&bd_lock);
		if (bd_dirtywait) {
			bd_dirtywait = 0;
			wakeup(&bd_dirtywait);
		}
		mtx_unlock(&bd_lock);
	}
}

void
bdirty(struct buf *bp)
{

	KASSERT(bp->b_bufobj != NULL, ("bdirty: no b_bufobj %p", bp));
	KASSERT(bp->b_qindex == QUEUE_NONE, ("bdirty: %p on a queue", bp));
	bp->b_flags &= ~B_RELBUF;
	bp->b_iocmd = BIO_WRITE;
	if ((bp->b_flags & B_DELWRI) == 0) {
		bp->b_flags |= B_DELWRI;
		reassignbuf(bp);
		bdirtyadd(bp);
	}
}

void
bundirty(struct buf *bp)
{

	KASSERT(bp->b_bufobj != NULL, ("bundirty: no b_bufobj %p", bp));
	KASSERT(bp->b_qindex == QUEUE_NONE, ("bundirty: %p on a queue", bp));
	if (bp->b_flags & B_DELWRI) {
		bp->b_flags &= ~B_DELWRI;
		reassignbuf(bp);
		bdirtysub(bp);
	}
	bp->b_flags &= ~B_DEFERRED;
}

static void
brelse_bkgrderr(struct buf *bp)
{

	BO_LOCK(bp->b_bufobj);
	bp->b_vflags &= ~BV_BKGRDERR;
	BO_UNLOCK(bp->b_bufobj);
}

void
brelse(struct buf *bp)
{

	if (bp == NULL)
		return;
	KASSERT((bp->b_flags & (B_CLUSTER | B_PAGING)) == 0,
	    ("brelse: B_PAGING or B_CLUSTER bp %p", bp));
	if (BUF_LOCKRECURSED(bp)) {
		BUF_UNLOCK(bp);
		return;
	}
	if (bp->b_flags & B_MANAGED) {
		bqrelse(bp);
		return;
	}
	if (LIST_EMPTY(&bp->b_dep))
		bp->b_flags &= ~B_IOSTARTED;

	/* The write of the copy of this buffer failed: write it again. */
	if ((bp->b_vflags & (BV_BKGRDINPROG | BV_BKGRDERR)) == BV_BKGRDERR) {
		brelse_bkgrderr(bp);
		bdirty(bp);
	}
	if (bp->b_iocmd == BIO_WRITE && (bp->b_ioflags & BIO_ERROR) &&
	    (bp->b_flags & B_INVALONERR)) {
		bp->b_flags |= B_INVAL | B_RELBUF | B_NOCACHE;
		bp->b_flags &= ~(B_ASYNC | B_CACHE);
	}
	if (bp->b_iocmd == BIO_WRITE && (bp->b_ioflags & BIO_ERROR) &&
	    (bp->b_error != ENXIO || !LIST_EMPTY(&bp->b_dep)) &&
	    !(bp->b_flags & B_INVAL)) {
		/* A write that failed: keep the data for a later write. */
		bp->b_ioflags &= ~BIO_ERROR;
		bdirty(bp);
	} else if ((bp->b_flags & (B_NOCACHE | B_INVAL)) ||
	    (bp->b_ioflags & BIO_ERROR) || bp->b_bufsize <= 0) {
		bp->b_flags |= B_INVAL;
		if (!LIST_EMPTY(&bp->b_dep))
			buf_deallocate(bp);
	}
	if (bp->b_flags & B_DELWRI)
		bp->b_flags &= ~B_RELBUF;

	if (bp->b_flags & (B_INVAL | B_RELBUF)) {
		if (bp->b_vflags & BV_BKGRDINPROG)
			panic("brelse: %p has a write of its copy", bp);
		if (bp->b_flags & B_DELWRI) {
			bp->b_flags &= ~B_DELWRI;
			bdirtysub(bp);
		}
		bp->b_flags &= ~B_CACHE;
		if (bp->b_vp != NULL)
			brelvp(bp);
		allocbuf(bp, 0);
		buf_free(bp);
		return;
	}
	bp->b_flags &= ~(B_ASYNC | B_NOCACHE | B_RELBUF | B_DIRECT |
	    B_NOREUSE);
	bp->b_xflags &= ~BX_CVTENXIO;
	binsfree(bp, (bp->b_flags & B_DELWRI) ? QUEUE_DIRTY : QUEUE_CLEAN);
}

/* Release a buffer that is good to keep. */
void
bqrelse(struct buf *bp)
{

	KASSERT((bp->b_flags & (B_CLUSTER | B_PAGING)) == 0,
	    ("bqrelse: B_PAGING or B_CLUSTER bp %p", bp));
	if (BUF_LOCKRECURSED(bp)) {
		BUF_UNLOCK(bp);
		return;
	}
	bp->b_flags &= ~(B_ASYNC | B_NOCACHE | B_AGE | B_RELBUF);
	bp->b_xflags &= ~BX_CVTENXIO;
	if (LIST_EMPTY(&bp->b_dep))
		bp->b_flags &= ~B_IOSTARTED;
	if (bp->b_flags & B_MANAGED) {
		bremfree(bp);
		BUF_UNLOCK(bp);
		return;
	}
	if ((bp->b_vflags & (BV_BKGRDINPROG | BV_BKGRDERR)) == BV_BKGRDERR) {
		brelse_bkgrderr(bp);
		bdirty(bp);
	}
	if ((bp->b_flags & (B_DELWRI | B_NOREUSE)) == B_NOREUSE ||
	    (bp->b_flags & B_INVAL) != 0) {
		brelse(bp);
		return;
	}
	binsfree(bp, (bp->b_flags & B_DELWRI) ? QUEUE_DIRTY : QUEUE_CLEAN);
}

/* Release a buffer as the IO_* flags of the caller tell. */
void
vfs_bio_set_flags(struct buf *bp, int ioflag)
{

	if ((ioflag & IO_DIRECT) != 0)
		bp->b_flags |= B_DIRECT;
	if ((ioflag & IO_EXT) != 0)
		bp->b_xflags |= BX_ALTDATA;
	if ((ioflag & IO_DIRECT) != 0 && LIST_EMPTY(&bp->b_dep))
		bp->b_flags |= B_RELBUF;
}

void
vfs_bio_brelse(struct buf *bp, int ioflag)
{

	vfs_bio_set_flags(bp, ioflag);
	if (bp->b_flags & B_RELBUF)
		brelse(bp);
	else
		bqrelse(bp);
}

/*
 * I/O.
 */
void
bufstrategy(struct bufobj *bo, struct buf *bp)
{
	struct vnode *vp = bp->b_vp;
	int i __diagused;

	KASSERT(vp == bo2vnode(bo), ("bufstrategy: %p", bp));
	i = VOP_STRATEGY(vp, bp);
	KASSERT(i == 0, ("VOP_STRATEGY failed bp=%p vp=%p", bp, bp->b_vp));
}

void
bdone(struct buf *bp)
{
	struct mtx *mtxp = mtx_pool_find(mtxpool_sleep, bp);

	mtx_lock(mtxp);
	bp->b_flags |= B_DONE;
	wakeup(bp);
	mtx_unlock(mtxp);
}

void
bwait(struct buf *bp, u_char pri, const char *wchan)
{
	struct mtx *mtxp = mtx_pool_find(mtxpool_sleep, bp);

	mtx_lock(mtxp);
	while ((bp->b_flags & B_DONE) == 0)
		msleep(bp, mtxp, pri, wchan, 0);
	mtx_unlock(mtxp);
}

int
bufwait(struct buf *bp)
{

	bwait(bp, PRIBIO, bp->b_iocmd == BIO_READ ? "biord" : "biowr");
	if (bp->b_flags & B_EINTR) {
		bp->b_flags &= ~B_EINTR;
		return (EINTR);
	}
	if (bp->b_ioflags & BIO_ERROR)
		return (bp->b_error ? bp->b_error : EIO);
	return (0);
}

/* The I/O of a buffer ended. */
void
bufdone(struct buf *bp)
{
	struct bufobj *dropobj = NULL;
	void (*biodone)(struct buf *);

	KASSERT(!(bp->b_flags & B_DONE), ("bufdone: %p is done", bp));
	runningbufwakeup(bp);
	if (bp->b_iocmd == BIO_WRITE)
		dropobj = bp->b_bufobj;
	if ((biodone = bp->b_iodone) != NULL) {
		bp->b_iodone = NULL;
		(*biodone)(bp);
		if (dropobj != NULL)
			bufobj_wdrop(dropobj);
		return;
	}
	if (bp->b_iocmd == BIO_READ && !(bp->b_flags & (B_INVAL | B_NOCACHE)) &&
	    !(bp->b_ioflags & BIO_ERROR))
		bp->b_flags |= B_CACHE;
	if (!LIST_EMPTY(&bp->b_dep))
		buf_complete(bp);
	if ((bp->b_flags & B_CKHASH) != 0) {
		bp->b_flags &= ~B_CKHASH;
		(*bp->b_ckhashcalc)(bp);
	}
	if (bp->b_flags & B_ASYNC) {
		if ((bp->b_flags & (B_NOCACHE | B_INVAL | B_RELBUF)) ||
		    (bp->b_ioflags & BIO_ERROR))
			brelse(bp);
		else
			bqrelse(bp);
	} else
		bdone(bp);
	if (dropobj != NULL)
		bufobj_wdrop(dropobj);
}

long
runningbufclaim(struct buf *bp, int space)
{

	bp->b_runningbufspace = space;
	return (atomic_fetchadd_long(&runningbufspace, space));
}

void
runningbufwakeup(struct buf *bp)
{
	long space, old;

	if ((space = bp->b_runningbufspace) == 0)
		return;
	bp->b_runningbufspace = 0;
	old = atomic_fetchadd_long(&runningbufspace, -space);
	if (old >= lorunningspace && old - space < lorunningspace) {
		mtx_lock(&bd_lock);
		if (bd_runwait) {
			bd_runwait = 0;
			wakeup(&bd_runwait);
		}
		mtx_unlock(&bd_lock);
	}
}

void
waitrunningbufspace(void)
{

	mtx_lock(&bd_lock);
	while (runningbufspace > hirunningspace) {
		bd_runwait = 1;
		msleep(&bd_runwait, &bd_lock, PVM, "wdrain", 0);
	}
	mtx_unlock(&bd_lock);
}

/* Prepare a buffer for a read of its block. */
static void
breadinit(struct buf *bp, struct ucred *cred, int flags,
    void (*ckhashfunc)(struct buf *))
{

	curthread->td_ru.ru_inblock++;
	bp->b_iocmd = BIO_READ;
	bp->b_flags &= ~B_INVAL;
	if ((flags & GB_CKHASH) != 0) {
		bp->b_flags |= B_CKHASH;
		bp->b_ckhashcalc = ckhashfunc;
	}
	if ((flags & GB_CVTENXIO) != 0)
		bp->b_xflags |= BX_CVTENXIO;
	bp->b_ioflags &= ~BIO_ERROR;
	bp->b_error = 0;
	if (bp->b_rcred == NOCRED && cred != NOCRED)
		bp->b_rcred = crhold(cred);
	bp->b_iooffset = dbtob(bp->b_blkno);
}

/*
 * Read a block, and start the reads of 'cnt' more blocks. Give the buffer
 * locked.
 */
int
breadn_flags(struct vnode *vp, daddr_t blkno, daddr_t dblkno, int size,
    daddr_t *rablkno, int *rabsize, int cnt, struct ucred *cred, int flags,
    void (*ckhashfunc)(struct buf *), struct buf **bpp)
{
	struct buf *bp, *rabp;
	bool readwait = false;
	int error, i;

	error = getblkx(vp, blkno, dblkno, size, 0, 0, flags, &bp);
	if (error != 0) {
		*bpp = NULL;
		return (error);
	}
	flags &= ~GB_NOSPARSE;
	*bpp = bp;
	if ((bp->b_flags & B_CACHE) == 0) {
		breadinit(bp, cred, flags, ckhashfunc);
		bstrategy(bp);
		readwait = true;
	}
	for (i = 0; i < cnt; i++) {
		if (inmem(vp, rablkno[i]) ||
		    getblkx(vp, rablkno[i], rablkno[i], rabsize[i], 0, 0,
		    flags | GB_LOCK_NOWAIT, &rabp) != 0)
			continue;
		if ((rabp->b_flags & B_CACHE) != 0) {
			brelse(rabp);
			continue;
		}
		breadinit(rabp, cred, flags, ckhashfunc);
		rabp->b_flags |= B_ASYNC;
		BUF_KERNPROC(rabp);
		bstrategy(rabp);
	}
	if (readwait && (error = bufwait(bp)) != 0) {
		brelse(bp);
		*bpp = NULL;
	}
	return (error);
}

/* Write a buffer; wait for the end unless it has B_ASYNC. */
int
bufwrite(struct buf *bp)
{
	int error;
	long space;
	bool async, vp_md;

	if ((bp->b_bufobj->bo_flag & BO_DEAD) != 0) {
		bp->b_flags |= B_INVAL | B_RELBUF;
		bp->b_flags &= ~B_CACHE;
		brelse(bp);
		return (ENXIO);
	}
	if ((bp->b_flags & B_INVAL) != 0) {
		brelse(bp);
		return (0);
	}
	KASSERT((bp->b_vflags & BV_BKGRDINPROG) == 0,
	    ("bufwrite: %p has a write of its copy", bp));
	async = (bp->b_flags & B_ASYNC) != 0;
	vp_md = bp->b_vp != NULL && (bp->b_vp->v_vflag & VV_MD) != 0;

	/* The count comes first: a buffer object with no dirty buffers and
	 * a count of 0 is clean.
	 */
	bufobj_wref(bp->b_bufobj);
	bundirty(bp);
	bp->b_flags &= ~B_DONE;
	bp->b_ioflags &= ~BIO_ERROR;
	bp->b_error = 0;
	bp->b_flags |= B_CACHE;
	bp->b_iocmd = BIO_WRITE;
	space = runningbufclaim(bp, bp->b_bufsize);
	curthread->td_ru.ru_oublock++;
	if (async)
		BUF_KERNPROC(bp);
	bp->b_iooffset = dbtob(bp->b_blkno);
	bstrategy(bp);
	if (!async) {
		error = bufwait(bp);
		brelse(bp);
		return (error);
	}
	/* The threads that clean the cache must not wait here. */
	if (space > hirunningspace &&
	    (curthread->td_pflags & TDP_NORUNNINGBUF) == 0 && !vp_md)
		waitrunningbufspace();
	return (0);
}

void
bawrite(struct buf *bp)
{

	bp->b_flags |= B_ASYNC;
	(void)bwrite(bp);
}

/*
 * Write a buffer before all the later writes of the thread. The write is
 * synchronous: the order then does not depend on the queue of the writes.
 */
void
babarrierwrite(struct buf *bp)
{

	bp->b_flags &= ~B_ASYNC;
	(void)bwrite(bp);
}

int
bbarrierwrite(struct buf *bp)
{

	bp->b_flags &= ~B_ASYNC;
	return (bwrite(bp));
}

/* The I/O queue puts the neighbors of a write together (geom.c). */
int
vfs_bio_awrite(struct buf *bp)
{
	int size = bp->b_bufsize;

	bremfree(bp);
	bp->b_flags |= B_ASYNC;
	(void)bwrite(bp);
	return (size);
}

/* Mark a buffer dirty and release it: a later write has the data. */
void
bdwrite(struct buf *bp)
{
	struct thread *td = curthread;
	struct vnode *vp = bp->b_vp;

	KASSERT(bp->b_bufobj != NULL, ("bdwrite: no b_bufobj %p", bp));
	if (bp->b_flags & B_INVAL) {
		brelse(bp);
		return;
	}
	if ((td->td_pflags & (TDP_COWINPROGRESS | TDP_INBDFLUSH)) == 0) {
		td->td_pflags |= TDP_INBDFLUSH;
		BO_BDFLUSH(bp->b_bufobj, bp);
		td->td_pflags &= ~TDP_INBDFLUSH;
	}
	bdirty(bp);
	bp->b_flags |= B_CACHE;
	/* Find the place on the disk now: the metadata is in memory. */
	if (vp->v_type != VCHR && bp->b_lblkno == bp->b_blkno)
		VOP_BMAP(vp, bp->b_lblkno, NULL, &bp->b_blkno, NULL, NULL);
	bqrelse(bp);
}

/* A vnode with too many dirty buffers: write some of them. */
void
bufbdflush(struct bufobj *bo, struct buf *bp)
{
	struct buf *nbp;

	if (bo->bo_dirty.bv_cnt > dirtybufthresh + 10) {
		(void)VOP_FSYNC(bp->b_vp, MNT_NOWAIT, curthread);
		altbufferflushes++;
	} else if (bo->bo_dirty.bv_cnt > dirtybufthresh) {
		BO_LOCK(bo);
		TAILQ_FOREACH(nbp, &bo->bo_dirty.bv_hd, b_bobufs) {
			if ((nbp->b_vflags & BV_BKGRDINPROG) != 0 ||
			    BUF_LOCK(nbp, LK_EXCLUSIVE | LK_NOWAIT, NULL))
				continue;
			if (bp == nbp)
				panic("bufbdflush: bp %p is dirty", bp);
			BO_UNLOCK(bo);
			if (buf_countdeps(nbp, 0) != 0) {
				BO_LOCK(bo);
				BUF_UNLOCK(nbp);
				continue;
			}
			bremfree(nbp);
			bawrite(nbp);
			dirtybufferflushes++;
			break;
		}
		if (nbp == NULL)
			BO_UNLOCK(bo);
	}
}

int
bufsync(struct bufobj *bo, int waitfor)
{

	return (VOP_FSYNC(bo2vnode(bo), waitfor, curthread));
}

/*
 * The buffer daemon writes the oldest dirty buffers when there are too
 * many.
 */
int
buf_dirty_count_severe(void)
{

	return (dirtyspace >= severedirtyspace);
}

void
bwillwrite(void)
{

	if (!buf_dirty_count_severe())
		return;
	bd_speedup();
	mtx_lock(&bd_lock);
	while (buf_dirty_count_severe()) {
		bd_dirtywait = 1;
		/* A buffer whose vnode was locked needs a new try. */
		msleep(&bd_dirtywait, &bd_lock, PVFS, "flswai", hz / 10);
		if (!bd_request) {
			bd_request = 1;
			wakeup(&bd_request);
		}
	}
	mtx_unlock(&bd_lock);
}

void
bd_speedup(void)
{

	if (bd_request)
		return;
	mtx_lock(&bd_lock);
	bd_request = 1;
	wakeup(&bd_request);
	mtx_unlock(&bd_lock);
}

/* Write a dirty buffer that the thread locked. Give true for a write. */
static bool
flushbuf(struct buf *bp, bool flushdeps)
{
	struct vnode *vp;
	struct mount *mp;

	if ((bp->b_vflags & BV_BKGRDINPROG) != 0 ||
	    (bp->b_flags & B_DELWRI) == 0 ||
	    (!LIST_EMPTY(&bp->b_dep) && !flushdeps &&
	    buf_countdeps(bp, 0) != 0)) {
		BUF_UNLOCK(bp);
		return (false);
	}
	if (bp->b_flags & B_INVAL) {
		bremfree(bp);
		brelse(bp);
		return (true);
	}
	/*
	 * The order of the locks is a vnode, then its buffers. The daemon
	 * has the buffer already, thus it only tries the lock of the vnode.
	 */
	vp = bp->b_vp;
	if (vn_start_write(vp, &mp, V_NOWAIT) != 0) {
		BUF_UNLOCK(bp);
		return (false);
	}
	if (vn_lock(vp, LK_EXCLUSIVE | LK_NOWAIT) != 0) {
		vn_finished_write(mp);
		BUF_UNLOCK(bp);
		return (false);
	}
	vfs_bio_awrite(bp);
	vn_finished_write(mp);
	VOP_UNLOCK(vp);
	return (true);
}

/*
 * Write buffers of the dirty queue of a shard, the oldest first, up to
 * 'target' buffers. A marker keeps the place in the queue.
 */
static int
flushshard(struct bq_shard *bq, struct buf *marker, int target, bool flushdeps)
{
	struct buf *bp;
	int flushed = 0;

	mtx_lock(&bq->lock);
	TAILQ_INSERT_HEAD(&bq->queue[QUEUE_DIRTY], marker, b_freelist);
	while (flushed < target &&
	    (bp = TAILQ_NEXT(marker, b_freelist)) != NULL) {
		TAILQ_REMOVE(&bq->queue[QUEUE_DIRTY], marker, b_freelist);
		TAILQ_INSERT_AFTER(&bq->queue[QUEUE_DIRTY], bp, marker,
		    b_freelist);
		if (BUF_LOCK(bp, LK_EXCLUSIVE | LK_NOWAIT, NULL) != 0)
			continue;
		mtx_unlock(&bq->lock);
		if (flushbuf(bp, flushdeps))
			flushed++;
		mtx_lock(&bq->lock);
	}
	TAILQ_REMOVE(&bq->queue[QUEUE_DIRTY], marker, b_freelist);
	mtx_unlock(&bq->lock);
	return (flushed);
}

static void
buf_daemon(void)
{
	struct buf *marker;
	int flushed, i;

	bufdaemontd = curthread;
	curthread->td_pflags |= TDP_NORUNNINGBUF | TDP_BUFNEED;
	marker = malloc(sizeof(*marker), M_BIOBUF, M_WAITOK | M_ZERO);
	for (;;) {
		mtx_lock(&bd_lock);
		if (!bd_request)
			msleep(&bd_request, &bd_lock, PVM, "psleep", hz);
		bd_request = 0;
		mtx_unlock(&bd_lock);
		while (dirtyspace > lodirtyspace) {
			flushed = 0;
			for (i = 0; i < BQ_SHARDS; i++)
				flushed += flushshard(&bq_shards[i], marker,
				    16, false);
			if (flushed == 0)
				for (i = 0; i < BQ_SHARDS; i++)
					flushed += flushshard(&bq_shards[i],
					    marker, 16, true);
			waitrunningbufspace();
			if (flushed == 0) {
				/* The vnodes of the buffers are in use. */
				pause("qsleep", hz / 10);
				break;
			}
		}
	}
}

static struct kproc_desc buf_kp = {
	"bufdaemon",
	buf_daemon,
	&bufdaemonproc
};
SYSINIT(bufdaemon, SI_SUB_KTHREAD_BUF, SI_ORDER_FIRST, kproc_start, &buf_kp);

/*
 * Buffer objects.
 */
void
bufobj_init(struct bufobj *bo, void *private)
{

	bo->bo_domain = 0;
	rw_init(BO_LOCKPTR(bo), "bufobj interlock");
	bo->bo_private = private;
	TAILQ_INIT(&bo->bo_clean.bv_hd);
	pctrie_init(&bo->bo_clean.bv_root);
	TAILQ_INIT(&bo->bo_dirty.bv_hd);
	pctrie_init(&bo->bo_dirty.bv_root);
}

void
bufobj_wrefl(struct bufobj *bo)
{

	ASSERT_BO_WLOCKED(bo);
	bo->bo_numoutput++;
}

void
bufobj_wref(struct bufobj *bo)
{

	BO_LOCK(bo);
	bo->bo_numoutput++;
	BO_UNLOCK(bo);
}

void
bufobj_wdrop(struct bufobj *bo)
{

	BO_LOCK(bo);
	KASSERT(bo->bo_numoutput > 0, ("bufobj_wdrop: no output"));
	if (--bo->bo_numoutput == 0 && (bo->bo_flag & BO_WWAIT)) {
		bo->bo_flag &= ~BO_WWAIT;
		wakeup(&bo->bo_numoutput);
	}
	BO_UNLOCK(bo);
}

int
bufobj_wwait(struct bufobj *bo, int slpflag, int timeo)
{
	int error;

	ASSERT_BO_WLOCKED(bo);
	while (bo->bo_numoutput) {
		bo->bo_flag |= BO_WWAIT;
		error = msleep(&bo->bo_numoutput, BO_LOCKPTR(bo),
		    slpflag | PRIBIO, "bo_wwait", timeo);
		if (error)
			return (error);
	}
	return (0);
}

/*
 * The data of a buffer. All of it is valid (B_CACHE) or none of it is.
 */
void
vfs_bio_clrbuf(struct buf *bp)
{

	if ((bp->b_flags & B_CACHE) == 0)
		bzero(bp->b_data, bp->b_bcount);
	bp->b_flags &= ~B_INVAL;
	bp->b_ioflags &= ~BIO_ERROR;
	bp->b_resid = 0;
}

void
vfs_bio_bzero_buf(struct buf *bp, int base, int size)
{

	bzero(bp->b_data + base, size);
}

void
vfs_bio_set_valid(struct buf *bp __unused, int base __unused,
    int size __unused)
{
}

void
vfs_busy_pages(struct buf *bp __unused, int clear_modify __unused)
{
}

void
vfs_unbusy_pages(struct buf *bp __unused)
{
}

/*
 * Clusters (vfs_cluster.c).
 */
void
cluster_init_vn(struct vn_clusterw *vnc)
{

	vnc->v_lasta = 0;
	vnc->v_clen = 0;
	vnc->v_cstart = 0;
	vnc->v_lastw = 0;
}

/*
 * Add the blocks from 'lbn' to a batch, up to 'max' blocks. All the blocks
 * are full blocks, and they are one area on the disk that starts at 'blkno'.
 * Stop at a block that has a buffer. Give the number of blocks.
 */
static int
cluster_ahead(struct vnode *vp, daddr_t lbn, daddr_t blkno, int size, int max,
    struct ucred *cred, struct fbsdvfs_plug *plug)
{
	struct buf *bp;
	int i;

	for (i = 0; i < max; i++) {
		if (inmem(vp, lbn + i) || getblkx(vp, lbn + i, blkno, size,
		    0, 0, GB_LOCK_NOWAIT, &bp) != 0)
			break;
		if ((bp->b_flags & (B_CACHE | B_DELWRI)) != 0) {
			bqrelse(bp);
			break;
		}
		bp->b_blkno = blkno + (daddr_t)i * btodb(size);
		breadinit(bp, cred, 0, NULL);
		/* A hit on this block starts the next batch. */
		if (i == max / 2)
			bp->b_flags |= B_RAM;
		bp->b_flags |= B_ASYNC;
		BUF_KERNPROC(bp);
		XBUF(bp)->plug = plug;
		bstrategy(bp);
	}
	return (i);
}

/*
 * Read a block of a file that has 'filesize' bytes. The caller reads
 * 'totread' bytes from the start of the block. With a sequential reader
 * ('seqcount'), also read the blocks after it. The thread itself does one
 * transfer for all the blocks that are together on the disk.
 */
int
cluster_read(struct vnode *vp, u_quad_t filesize, daddr_t lblkno, long size,
    struct ucred *cred, long totread, int seqcount, int gbflags,
    struct buf **bpp)
{
	struct fbsdvfs_plug plug;
	struct buf *bp;
	daddr_t blkno, ralbn, last;
	int error, max, n, run;

	error = getblkx(vp, lblkno, lblkno, size, 0, 0, gbflags, &bp);
	if (error != 0) {
		*bpp = NULL;
		return (error);
	}
	*bpp = bp;

	/* The size of a batch, in blocks. */
	max = vp->v_mount->mnt_iosize_max / size;
	n = seqcount > 1 ? imin(seqcount * 2, max) : 1;
	n = imax(n, (int)lmin(howmany(totread, size), max));
	last = filesize / size;			/* the first partial block */

	if ((bp->b_flags & B_CACHE) != 0) {
		if ((bp->b_flags & B_RAM) == 0)
			return (0);
		bp->b_flags &= ~B_RAM;
		if (seqcount <= 1)
			return (0);
		for (ralbn = lblkno + 1; ralbn < last && ralbn < lblkno + max;
		    ralbn++)
			if (!inmem(vp, ralbn))
				break;
		if (ralbn >= last || inmem(vp, ralbn) ||
		    VOP_BMAP(vp, ralbn, NULL, &blkno, &run, NULL) != 0 ||
		    blkno == -1)
			return (0);
		n = (int)lmin(lmin(run + 1, n), last - ralbn);
		fbsdvfs_plug_init(&plug);
		cluster_ahead(vp, ralbn, blkno, size, n, cred, &plug);
		fbsdvfs_plug_queue(&plug);
		return (0);
	}

	fbsdvfs_plug_init(&plug);
	run = 0;
	if (n > 1 && lblkno + 1 < last &&
	    (error = VOP_BMAP(vp, lblkno, NULL, &blkno, &run, NULL)) == 0)
		bp->b_blkno = blkno;
	/* A read error of the metadata comes back from the read. */
	breadinit(bp, cred, gbflags, NULL);
	XBUF(bp)->plug = &plug;
	bstrategy(bp);
	if (run > 0 && bp->b_blkno != -1) {
		n = (int)lmin(lmin(run, n - 1), last - lblkno - 1);
		cluster_ahead(vp, lblkno + 1, bp->b_blkno + btodb(size),
		    size, n, cred, &plug);
	}
	fbsdvfs_plug_run(&plug);
	error = bufwait(bp);
	if (error != 0) {
		brelse(bp);
		*bpp = NULL;
	}
	return (error);
}

/* Start the writes of the dirty blocks from 'lbn'. */
int
cluster_wbuild(struct vnode *vp, long size, daddr_t lbn, int len,
    int gbflags __unused)
{
	struct bufobj *bo = &vp->v_bufobj;
	struct buf *bp;
	int written = 0;

	for (; len > 0; lbn++, len--) {
		BO_LOCK(bo);
		bp = gbincore(bo, lbn);
		if (bp == NULL || (bp->b_vflags & BV_BKGRDINPROG) != 0) {
			BO_UNLOCK(bo);
			continue;
		}
		if (BUF_LOCK(bp, LK_EXCLUSIVE | LK_NOWAIT | LK_INTERLOCK,
		    BO_LOCKPTR(bo)) != 0)
			continue;
		if ((bp->b_flags & (B_DELWRI | B_INVAL)) != B_DELWRI ||
		    bp->b_bcount != size) {
			BUF_UNLOCK(bp);
			continue;
		}
		written += vfs_bio_awrite(bp);
	}
	return (written);
}

/*
 * Write a full block of a file later. A sequential writer starts the
 * write of a cluster when the cluster is complete, thus the dirty data of a
 * large file does not fill the cache.
 */
void
cluster_write(struct vnode *vp, struct vn_clusterw *vnc __unused,
    struct buf *bp, u_quad_t filesize __unused, int seqcount, int gbflags)
{
	daddr_t lbn = bp->b_lblkno;
	long size = bp->b_bcount;
	int n;

	n = vp->v_mount->mnt_iosize_max / size;
	bdwrite(bp);
	if (seqcount > 1 && lbn >= 0 && (lbn + 1) % n == 0)
		cluster_wbuild(vp, size, lbn + 1 - n, n, gbflags);
}
