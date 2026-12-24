/* This file contains the routines related to vnodes.
 * The entry points are:
 *
 *  get_vnode - increase counter and get details of an inode
 *  get_free_vnode - get a pointer to a free vnode obj
 *  find_vnode - find a vnode according to the FS endpoint and the inode num.
 *  use_vnode - get the vnode of a file that a lookup found
 *  dup_vnode - duplicate vnode (i.e. increase counter)
 *  put_vnode - drop vnode (i.e. decrease counter)
 */

#include "fs.h"
#include "vnode.h"
#include "vmnt.h"
#include "file.h"
#include <minix/vfsif.h>
#include <assert.h>
#include <sys/stat.h>
#include <fcntl.h>

/* The vnode table: the buckets, the reference counts, and the choice of a free
 * vnode. Threads in shared mode (threads.h) use it between
 * busy_enter(&table_busy) and busy_leave(&table_busy).
 */
static volatile int table_busy;

/* The vnodes by file system and inode number. A vnode stays in its bucket after
 * its last put, until get_free_vnode() gives it to another file.
 */
#define BUCKET(fs_e, ino) \
	(((unsigned) (ino) ^ (unsigned) (fs_e) * 31) & bucket_mask)
static struct vnode **buckets;
static unsigned bucket_mask;		/* the number of buckets - 1 */
static int free_hint;			/* where the search for a free vnode starts */

/* The time of the vnode table is the count of last puts. For each bucket,
 * 'put_time' has the time of the last one. See use_vnode().
 */
static unsigned table_time;
static unsigned *put_time;

/* Is vnode pointer reasonable? */
#if NDEBUG
#define SANEVP(v)
#define CHECKVN(v)
#define ASSERTVP(v)
#else
#define SANEVP(v) ((((v) >= &vnode[0] && (v) < &vnode[nr_vnodes])))

#define BADVP(v, f, l) printf("%s:%d: bad vp %p\n", f, l, v)

/* vp check that returns 0 for use in check_vrefs() */
#define CHECKVN(v) if(!SANEVP(v)) {				\
	BADVP(v, __FILE__, __LINE__);	\
	return 0;	\
}

/* vp check that panics */
#define ASSERTVP(v) if(!SANEVP(v)) { \
	BADVP(v, __FILE__, __LINE__); panic("bad vp"); }
#endif

#if LOCK_DEBUG
/*===========================================================================*
 *				check_vnode_locks_by_me			     *
 *===========================================================================*/
void check_vnode_locks_by_me(struct fproc *rfp)
{
/* Check whether this thread still has locks held on vnodes */
  struct vnode *vp;

  for (vp = &vnode[0]; vp < &vnode[nr_vnodes]; vp++) {
	if (tll_locked_by_me(&vp->v_lock)) {
		panic("Thread %d still holds vnode lock on vp %p call_nr=%d\n",
		      thread_id(), vp, job_call_nr);
	}
  }

  if (rfp->fp_vp_rdlocks != 0)
	panic("Thread %d still holds read locks on a vnode (%d) call_nr=%d\n",
	      thread_id(), rfp->fp_vp_rdlocks, job_call_nr);
}
#endif

/*===========================================================================*
 *				check_vnode_locks			     *
 *===========================================================================*/
void
check_vnode_locks(void)
{
  struct vnode *vp;
  int count = 0;

  for (vp = &vnode[0]; vp < &vnode[nr_vnodes]; vp++)
	if (is_vnode_locked(vp)) {
		count++;
	}

  if (count) panic("%d locked vnodes\n", count);
#if 0
  printf("check_vnode_locks OK\n");
#endif
}

/*===========================================================================*
 *				get_free_vnode				     *
 *===========================================================================*/
struct vnode *
get_free_vnode(void)
{
/* Find a free vnode slot in the vnode table (it's not actually allocated) */
  struct vnode *vp, **vpp;
  int i;

  for (i = 0; i < nr_vnodes; i++) {
	vp = &vnode[(free_hint + i) % nr_vnodes];
	if (vp->v_ref_count != 0 || is_vnode_locked(vp))
		continue;
	/* A thread that releases the lock has 't_busy' until the end. */
	__sync_synchronize();
	if (vp->v_lock.t_busy)
		continue;
	free_hint = (int) (vp - vnode) + 1;
	assert(vp->v_locks == NULL);

	if (vp->v_hashed) {
		vpp = &buckets[BUCKET(vp->v_fs_e, vp->v_inode_nr)];
		while (*vpp != vp)
			vpp = &(*vpp)->v_hash_next;
		*vpp = vp->v_hash_next;
		vp->v_hashed = FALSE;
	}
	vp->v_uid  = -1;
	vp->v_gid  = -1;
	vp->v_dev = NO_DEV;	/* else unmount() counts it for its old file */
	vp->v_sdev = NO_DEV;
	vp->v_mapfs_e = NONE;
	vp->v_mapfs_count = 0;
	vp->v_mapinode_nr = 0;
	vp->v_revive = FALSE;
	vp->v_seals = F_SEAL_SEAL;
	return(vp);
  }

  err_code = ENFILE;
  return(NULL);
}

/*===========================================================================*
 *				set_vnode_inode				     *
 *===========================================================================*/
void set_vnode_inode(struct vnode *vp, endpoint_t fs_e, ino_t ino)
{
/* Give the vnode from get_free_vnode() to a file. */
  struct vnode **vpp = &buckets[BUCKET(fs_e, ino)];

  assert(!vp->v_hashed);
  vp->v_fs_e = fs_e;
  vp->v_inode_nr = ino;
  vp->v_hash_next = *vpp;
  vp->v_hashed = TRUE;
  *vpp = vp;
}

/*===========================================================================*
 *				find_vnode				     *
 *===========================================================================*/
struct vnode *find_vnode(int fs_e, ino_t ino)
{
/* Find a specified (FS endpoint and inode number) vnode in the
 * vnode table. A vnode that put_vnode() released is still the vnode of the
 * file while threads that found it before wait for its lock (v_revive):
 * they use it again (advance()). Then there is one vnode for the file, and
 * all ends of a named pipe use the same vnode.
 */
  struct vnode *vp;

  for (vp = buckets[BUCKET(fs_e, ino)]; vp != NULL; vp = vp->v_hash_next)
	if ((vp->v_ref_count > 0 || vp->v_revive) &&
	    vp->v_inode_nr == ino && vp->v_fs_e == fs_e)
		return(vp);

  return(NULL);
}

/*===========================================================================*
 *				is_vnode_locked				     *
 *===========================================================================*/
int is_vnode_locked(struct vnode *vp)
{
/* Find out whether a thread holds a lock on this vnode or is trying to obtain
 * a lock. */
  ASSERTVP(vp);

  return(tll_islocked(&vp->v_lock) || tll_haspendinglock(&vp->v_lock));
}

/*===========================================================================*
 *				init_vnodes				     *
 *===========================================================================*/
void init_vnodes(void)
{
/* Allocate the vnode table and its buckets. There are approximately four
 * vnodes for each bucket.
 */
  struct vnode *vp;
  unsigned nr_buckets;

  nr_vnodes = env_table_size(VNODES_PARAM, VNODES_DEFAULT, VNODES_MIN,
	VNODES_MAX, TRUE);
  for (nr_buckets = 1; nr_buckets < (unsigned) nr_vnodes / 4; nr_buckets <<= 1)
	;
  bucket_mask = nr_buckets - 1;

  vnode = calloc(nr_vnodes, sizeof(vnode[0]));
  buckets = calloc(nr_buckets, sizeof(buckets[0]));
  put_time = calloc(nr_buckets, sizeof(put_time[0]));
  if (vnode == NULL || buckets == NULL || put_time == NULL)
	panic("no memory for %d vnodes", nr_vnodes);

  for (vp = &vnode[0]; vp < &vnode[nr_vnodes]; ++vp) {
	vp->v_fs_e = NONE;
	vp->v_mapfs_e = NONE;
	vp->v_inode_nr = 0;
	vp->v_ref_count = 0;
	vp->v_fs_count = 0;
	vp->v_mapfs_count = 0;
	vp->v_revive = FALSE;
	vp->v_hashed = FALSE;
	vp->v_locks = NULL;
	tll_init(&vp->v_lock);
  }
}

/*===========================================================================*
 *				lock_vnode				     *
 *===========================================================================*/
int lock_vnode(struct vnode *vp, tll_access_t locktype)
{
  int r;

  ASSERTVP(vp);

  r = tll_lock(&vp->v_lock, locktype);

#if LOCK_DEBUG
  if (locktype == VNODE_READ) {
	fp->fp_vp_rdlocks++;
  }
#endif

  if (r == EBUSY) return(r);
  return(OK);
}

/*===========================================================================*
 *				unlock_vnode				     *
 *===========================================================================*/
void unlock_vnode(struct vnode *vp)
{
#if LOCK_DEBUG
  int i;
  register struct vnode *rvp;
  struct worker_thread *w;
#endif
  ASSERTVP(vp);

#if LOCK_DEBUG
  /* Decrease read-only lock counter when not locked as VNODE_OPCL or
   * VNODE_WRITE */
  if (!tll_locked_by_me(&vp->v_lock)) {
	fp->fp_vp_rdlocks--;
  }

  for (i = 0; i < nr_vnodes; i++) {
	rvp = &vnode[i];

	w = rvp->v_lock.t_write;
	assert(w != self);
	while (w && w->w_next != NULL) {
		w = w->w_next;
		assert(w != self);
	}

	w = rvp->v_lock.t_serial;
	assert(w != self);
	while (w && w->w_next != NULL) {
		w = w->w_next;
		assert(w != self);
	}
  }
#endif

  tll_unlock(&vp->v_lock);
}

/*===========================================================================*
 *				vnode				     *
 *===========================================================================*/
void upgrade_vnode_lock(struct vnode *vp)
{
  ASSERTVP(vp);
  tll_upgrade(&vp->v_lock);
}

/*===========================================================================*
 *				dup_vnode				     *
 *===========================================================================*/
void dup_vnode(struct vnode *vp)
{
/* dup_vnode() is called to increment the vnode and therefore the
 * referred inode's counter.
 */
  ASSERTVP(vp);
  busy_enter(&table_busy);
  vp->v_ref_count++;
  busy_leave(&table_busy);
}

/*===========================================================================*
 *				vnode_time				     *
 *===========================================================================*/
unsigned vnode_time(void)
{
/* Give the time of the vnode table, for use_vnode(). */
  unsigned time;

  busy_enter(&table_busy);
  time = table_time;
  busy_leave(&table_busy);
  return(time);
}

/*===========================================================================*
 *				use_vnode				     *
 *===========================================================================*/
struct vnode *use_vnode(const struct node_details *res, tll_access_t locktype,
	unsigned time, struct vmnt **vmpp, int *locked)
{
/* A lookup found the file 'res', and the file system counted a reference for
 * it. 'time' is the time of the vnode table before the lookup. Give the vnode
 * of the file with one more reference and with a lock of type 'locktype'.
 * 'locked' is FALSE if the thread had a lock on the vnode before. If there is
 * no free vnode, return NULL with the error in 'err_code'.
 *
 * 'vmpp' has the vmnt that a lookup in shared mode locked, else it is NULL. Such a
 * lookup does not wait for a thread that has the read-serialized lock of the vmnt.
 * That thread can have the lock of the vnode and wait until the readers of the
 * vmnt leave. Thus this function unlocks the vmnt and sets '*vmpp' to NULL
 * before it waits for the vnode. do_umount() sees the thread in the queue of the
 * vnode, and later the reference.
 *
 * Another thread can open, change and close the file between the reply of the
 * file system and this call. The attributes in 'res' are then old. A last put
 * in the same bucket after 'time' shows that this is possible.
 */
  struct vnode *vp;
  struct vmnt *vmp;
  struct stat st;
  tll_access_t first_lock;
  int bucket, old;

  *locked = TRUE;
  /* A thread that waits for a last put of the vnode must not get a read-only
   * lock before the put is done.
   */
  first_lock = (locktype == VNODE_READ) ? VNODE_OPCL : locktype;

  busy_enter(&table_busy);
  vp = find_vnode(res->fs_e, res->inode_nr);
  if (vp != NULL && (thread_is_shared() || vmpp != NULL)) {
	if (vp->v_ref_count > 0 && tll_trylock(&vp->v_lock, locktype)) {
		vp->v_ref_count++;
		vp->v_fs_count++;
		busy_leave(&table_busy);
		return(vp);
	}
	busy_leave(&table_busy);
	(void) thread_exclusive();
	vp = find_vnode(res->fs_e, res->inode_nr);
  }

  if (vp != NULL) {
	if (vmpp != NULL && *vmpp != NULL) {
		unlock_vmnt(*vmpp);
		*vmpp = NULL;
	}
	*locked = (lock_vnode(vp, first_lock) != EBUSY);

	/* The last put of the vnode can be done when the thread gets the
	 * lock. */
	if (vp->v_ref_count == 0) {
		/* The lookup increased the count of the file system before,
		 * thus the file system has one reference after the put. The
		 * other data is valid, because the vnode had a pending lock:
		 * get_free_vnode() did not give it to another file.
		 * put_vnode() removed the mapping of a named pipe (the mapped
		 * FS freed its node), so an open maps the vnode again. */
		assert(vp->v_mapfs_e == NONE);
		vp->v_fs_count = 1;
		vp->v_revive = FALSE;
	} else {
		vp->v_fs_count++;	/* We got a reference from the FS */
	}
	vp->v_ref_count++;
	if (*locked && first_lock != locktype)
		tll_downgrade(&vp->v_lock);
	return(vp);
  }

  /* The file system can end after its reply: then its mounts are gone. */
  if ((vmp = find_vmnt(res->fs_e, res->inode_nr)) == NULL) {
	busy_leave(&table_busy);
	err_code = EIO;
	return(NULL);
  }
  if ((vp = get_free_vnode()) == NULL) {
	busy_leave(&table_busy);
	(void) req_putnode(res->fs_e, res->inode_nr, 1);
	err_code = ENFILE;
	return(NULL);
  }
  if (!tll_trylock(&vp->v_lock, first_lock))
	panic("use_vnode: a free vnode has a lock");

  set_vnode_inode(vp, res->fs_e, res->inode_nr);
  vp->v_mode = res->fmode;
  vp->v_size = res->fsize;
  vp->v_uid = res->uid;
  vp->v_gid = res->gid;
  vp->v_sdev = res->dev;
  vp->v_vmnt = vmp;
  vp->v_dev = vmp->m_dev;
  vp->v_fs_count = 1;
  vp->v_ref_count = 1;

  bucket = BUCKET(res->fs_e, res->inode_nr);
  old = (int) (put_time[bucket] - time) > 0;
  busy_leave(&table_busy);

  /* The lock keeps other threads away from the vnode in the meantime. */
  if (old && req_getstat(vp->v_fs_e, vp->v_inode_nr, &st) == OK) {
	vp->v_mode = st.st_mode;
	vp->v_size = st.st_size;
	vp->v_uid = st.st_uid;
	vp->v_gid = st.st_gid;
  }
  if (first_lock != locktype)
	tll_downgrade(&vp->v_lock);
  return(vp);
}


/*===========================================================================*
 *				put_vnode				     *
 *===========================================================================*/
void put_vnode(struct vnode *vp)
{
/* Decrease vnode's usage counter and decrease inode's usage counter in the
 * corresponding FS process. Decreasing the fs_count each time we decrease the
 * ref count would lead to poor performance. Instead, only decrease fs_count
 * when the ref count hits zero. However, this could lead to fs_count to wrap.
 * To prevent this, we drop the counter to 1 when the counter hits 256.
 * We maintain fs_count as a sanity check to make sure VFS and the FS are in
 * sync.
 */
  int r, lock_vp;

  ASSERTVP(vp);

  /* If other references stay, only the count changes. */
  busy_enter(&table_busy);
  if (vp->v_ref_count > 1 && vp->v_fs_count <= 256) {
	vp->v_ref_count--;
	busy_leave(&table_busy);
	return;
  }
  busy_leave(&table_busy);

  /* Lock vnode. It's quite possible this thread already has a lock on this
   * vnode. That's no problem, because the reference counter will not decrease
   * to zero in that case. However, if the counter does decrease to zero *and*
   * is already locked, we have a consistency problem somewhere. */
  lock_vp = lock_vnode(vp, VNODE_OPCL);

  /* use_vnode() does not take a reference while this thread has the lock. */
  busy_enter(&table_busy);
  if (vp->v_ref_count > 1) {
	/* Decrease counter */
	vp->v_ref_count--;
	busy_leave(&table_busy);
	if (vp->v_fs_count > 256)
		vnode_clean_refs(vp);
	if (lock_vp != EBUSY) unlock_vnode(vp);
	return;
  }
  busy_leave(&table_busy);

  /* If we already had a lock, there is a consistency problem */
  assert(lock_vp != EBUSY);
  upgrade_vnode_lock(vp); /* Acquire exclusive access */

  /* A vnode that's not in use can't be put back. */
  if (vp->v_ref_count <= 0)
	panic("put_vnode failed: bad v_ref_count %d\n", vp->v_ref_count);

  /* fs_count should indicate that the file is in use. */
  if (vp->v_fs_count <= 0)
	panic("put_vnode failed: bad v_fs_count %d\n", vp->v_fs_count);

  /* Tell FS we don't need this inode to be open anymore. */
  r = OK;
  if (find_fs(vp->v_fs_e) != NULL)	/* else the FS is gone */
	r = req_putnode(vp->v_fs_e, vp->v_inode_nr, vp->v_fs_count);

  if (r != OK) {
	printf("VFS: putnode failed: %d\n", r);
	util_stacktrace();
  }

  /* This inode could've been mapped. If so, tell mapped FS to close it as
   * well. If mapped onto same FS, this putnode is not needed. The mapped
   * FS frees its node, so remove the mapping: a lookup that found this
   * vnode before the put can use the vnode again (see advance() in
   * path.c), and an open must then make a new mapping. */
  if (vp->v_mapfs_e != NONE && vp->v_mapfs_e != vp->v_fs_e)
	req_putnode(vp->v_mapfs_e, vp->v_mapinode_nr, vp->v_mapfs_count);
  vp->v_mapfs_e = NONE;
  vp->v_mapinode_nr = 0;

  busy_enter(&table_busy);
  vp->v_fs_count = 0;
  vp->v_ref_count = 0;
  vp->v_mapfs_count = 0;
  put_time[BUCKET(vp->v_fs_e, vp->v_inode_nr)] = ++table_time;

  /* Threads that found the vnode before the put wait for its lock. */
  vp->v_revive = tll_haspendinglock(&vp->v_lock);
  busy_leave(&table_busy);

  unlock_vnode(vp);
}


/*===========================================================================*
 *				vnode_clean_refs			     *
 *===========================================================================*/
void vnode_clean_refs(struct vnode *vp)
{
/* Tell the underlying FS to drop all references but one. */
  int count;

  if (vp == NULL) return;
  busy_enter(&table_busy);
  if ((count = vp->v_fs_count - 1) > 0)
	vp->v_fs_count = 1;
  busy_leave(&table_busy);
  if (count > 0)
	req_putnode(vp->v_fs_e, vp->v_inode_nr, count);
}
