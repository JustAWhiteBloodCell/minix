/* Virtual mount table related routines.
 *
 */

#include "fs.h"
#include "vmnt.h"
#include "vnode.h"
#include <assert.h>
#include <stdlib.h>
#include <string.h>

/* For each process slot, a mount of the file server in it, or NULL. */
static struct vmnt *fs_mount[NR_PROCS];

static int is_vmnt_locked(struct vmnt *vmp);
static void clear_vmnt(struct vmnt *vmp);

/* Is vmp pointer reasonable? */
#define SANEVMP(v) ((((v) >= &vmnt[0] && (v) < &vmnt[nr_mnts])))
#define BADVMP(v, f, l) printf("%s:%d: bad vmp %p\n", f, l, v)
/* vp check that panics */
#define ASSERTVMP(v) if(!SANEVMP(v)) { \
	BADVMP(v, __FILE__, __LINE__); panic("bad vmp"); }

#if LOCK_DEBUG
/*===========================================================================*
 *				check_vmnt_locks_by_me			     *
 *===========================================================================*/
void check_vmnt_locks_by_me(struct fproc *rfp)
{
/* Check whether this thread still has locks held on vmnts */
  struct vmnt *vmp;

  for (vmp = &vmnt[0]; vmp < &vmnt[nr_mnts]; vmp++) {
	if (tll_locked_by_me(&vmp->m_lock))
		panic("Thread %d still holds vmnt lock on vmp %p call_nr=%d\n",
		      thread_id(), vmp, job_call_nr);
  }

  if (rfp->fp_vmnt_rdlocks != 0)
	panic("Thread %d still holds read locks on a vmnt (%d) call_nr=%d\n",
	      thread_id(), rfp->fp_vmnt_rdlocks, job_call_nr);
}
#endif

/*===========================================================================*
 *				check_vmnt_locks			     *
 *===========================================================================*/
void
check_vmnt_locks(void)
{
  struct vmnt *vmp;
  int count = 0;

  for (vmp = &vmnt[0]; vmp < &vmnt[nr_mnts]; vmp++)
	if (is_vmnt_locked(vmp)) {
		count++;
		printf("vmnt %p is %s, fs_e=%d dev=%llx\n", vmp, (tll_islocked(&vmp->m_lock) ? "locked":"pending locked"), vmp->m_fs_e, (unsigned long long)vmp->m_dev);
	}

  if (count) panic("%d locked vmnts\n", count);
#if 0
  printf("check_vmnt_locks OK\n");
#endif
}

/*===========================================================================*
 *                             mark_vmnt_free				     *
 *===========================================================================*/
void mark_vmnt_free(struct vmnt *vmp)
{
  struct vmnt *vp;
  endpoint_t fs_e = vmp->m_fs_e;

  ASSERTVMP(vmp);

  vmp->m_fs_e = NONE;
  vmp->m_dev = NO_DEV;
  while (vmnt_end > &vmnt[0] && vmnt_end[-1].m_dev == NO_DEV)
	vmnt_end--;

  /* The file server can have other mounts. Prefer one that is complete: its
   * m_fs_flags are valid. */
  if (fs_e == NONE || fs_mount[_ENDPOINT_P(fs_e)] != vmp) return;
  fs_mount[_ENDPOINT_P(fs_e)] = NULL;
  for (vp = &vmnt[0]; vp < vmnt_end; vp++) {
	if (vp->m_fs_e != fs_e) continue;
	fs_mount[_ENDPOINT_P(fs_e)] = vp;
	if (!(vp->m_flags & VMNT_MOUNTING)) break;
  }
}

/*===========================================================================*
 *                             use_vmnt					     *
 *===========================================================================*/
void use_vmnt(struct vmnt *vmp, endpoint_t fs_e)
{
/* The vmnt belongs to the file server 'fs_e'. */
  struct vmnt **first = &fs_mount[_ENDPOINT_P(fs_e)];

  ASSERTVMP(vmp);

  vmp->m_fs_e = fs_e;
  if (*first == NULL || (*first)->m_fs_e != fs_e)
	*first = vmp;
}

/*===========================================================================*
 *                             set_vmnt_fs_flags			     *
 *===========================================================================*/
void set_vmnt_fs_flags(struct vmnt *vmp, unsigned int fs_flags)
{
/* The file server has done the mount and gave its flags. find_vmnt() looks at
 * the flags of the mount in 'fs_mount'. A different mount there can still be
 * without flags.
 */
  vmp->m_fs_flags = fs_flags;
  fs_mount[_ENDPOINT_P(vmp->m_fs_e)] = vmp;
}

/*===========================================================================*
 *                             clear_vmnt				     *
 *===========================================================================*/
static void clear_vmnt(struct vmnt *vmp)
{
/* Reset vmp to initial parameters */
  ASSERTVMP(vmp);

  vmp->m_fs_e = NONE;
  vmp->m_dev = NO_DEV;
  vmp->m_flags = 0;
  vmp->m_fs_flags = 0;
  vmp->m_mounted_on = NULL;
  vmp->m_root_node = NULL;
  vmp->m_label[0] = '\0';
  vmp->m_comm.c_max_reqs = 1;
  vmp->m_comm.c_cur_reqs = 0;
  vmp->m_comm.c_req_queue = NULL;
}

/*===========================================================================*
 *                             get_free_vmnt				     *
 *===========================================================================*/
struct vmnt *get_free_vmnt(dev_t dev)
{
/* Take a free vmnt for the device. The caller can lock the vmnt without a wait. */
  struct vmnt *vmp;

  for (vmp = &vmnt[0]; vmp < &vmnt[nr_mnts]; ++vmp) {
	if (vmp->m_dev == NO_DEV && !is_vmnt_locked(vmp)) {
		clear_vmnt(vmp);
		vmp->m_dev = dev;
		if (vmnt_end <= vmp) vmnt_end = vmp + 1;
		return(vmp);
	}
  }

  return(NULL);
}

/*===========================================================================*
 *                             find_vmnt				     *
 *===========================================================================*/
struct vmnt *find_vmnt(endpoint_t fs_e, ino_t ino)
{
/* Find the vmnt of the inode 'ino' of the file server 'fs_e'. The inode number
 * matters only if the server has several mounts.
 */
  struct vmnt *vmp;
  unsigned int number;

  if ((vmp = find_fs(fs_e)) == NULL || !(vmp->m_fs_flags & RES_MULTIMOUNT))
	return(vmp);

  number = FS_INO_MOUNT(ino);
  if (number < 1 || number > nr_mnts) return(NULL);
  vmp = &vmnt[number - 1];
  return(vmp->m_fs_e == fs_e ? vmp : NULL);
}

/*===========================================================================*
 *                             find_fs					     *
 *===========================================================================*/
struct vmnt *find_fs(endpoint_t fs_e)
{
/* Find a vmnt of the file server 'fs_e'. Return NULL if it has none. */
  struct vmnt *vmp;
  int slot = _ENDPOINT_P(fs_e);

  if (slot < 0 || slot >= NR_PROCS) return(NULL);
  vmp = fs_mount[slot];
  return(vmp != NULL && vmp->m_fs_e == fs_e ? vmp : NULL);
}

/*===========================================================================*
 *                             file_number				     *
 *===========================================================================*/
ino_t file_number(const struct vnode *vp)
{
/* Give the inode number as programs know it (st_ino, d_ino). */

  return((vp->v_vmnt->m_fs_flags & RES_MULTIMOUNT) ?
	FS_INO_NR(vp->v_inode_nr) : vp->v_inode_nr);
}

/*===========================================================================*
 *                             vmnt_in_callback				     *
 *===========================================================================*/
int vmnt_in_callback(endpoint_t fs_e)
{
/* Does the file server make a call to VFS that is not complete? */
  struct vmnt *vmp;

  for (vmp = &vmnt[0]; vmp < vmnt_end; vmp++)
	if (vmp->m_fs_e == fs_e && (vmp->m_flags & VMNT_CALLBACK))
		return(TRUE);
  return(FALSE);
}

/*===========================================================================*
 *                             vmnt_set_callback			     *
 *===========================================================================*/
void vmnt_set_callback(endpoint_t fs_e, int callback)
{
/* A call of the file server starts or ends. */
  struct vmnt *vmp;

  for (vmp = &vmnt[0]; vmp < vmnt_end; vmp++) {
	if (vmp->m_fs_e != fs_e) continue;
	if (callback) {
		vmp->m_flags |= VMNT_CALLBACK;
		if (vmp->m_flags & VMNT_MOUNTING)
			vmp->m_flags |= VMNT_FORCEROOTBSF;
	} else
		vmp->m_flags &= ~VMNT_CALLBACK;
  }
}

/*===========================================================================*
 *                             init_vmnts				     *
 *===========================================================================*/
void init_vmnts(void)
{
/* Initialize vmnt table */
  struct vmnt *vmp;

  nr_mnts = env_table_size(MNTS_PARAM, MNTS_DEFAULT, MNTS_MIN, MNTS_MAX,
	TRUE);
  if ((vmnt = calloc(nr_mnts, sizeof(vmnt[0]))) == NULL)
	panic("no memory for %u mounts", nr_mnts);
  for (vmp = &vmnt[0]; vmp < &vmnt[nr_mnts]; vmp++) {
	clear_vmnt(vmp);
	tll_init(&vmp->m_lock);
  }
  vmnt_end = &vmnt[0];
}

/*===========================================================================*
 *                             is_vmnt_locked				     *
 *===========================================================================*/
static int is_vmnt_locked(struct vmnt *vmp)
{
  ASSERTVMP(vmp);
  return(tll_islocked(&vmp->m_lock) || tll_haspendinglock(&vmp->m_lock));
}

/*===========================================================================*
 *                             lock_vmnt				     *
 *===========================================================================*/
int lock_vmnt(struct vmnt *vmp, tll_access_t locktype)
{
  int r;
  tll_access_t initial_locktype;

  ASSERTVMP(vmp);

  initial_locktype = (locktype == VMNT_EXCL) ? VMNT_WRITE : locktype;

  if (vmp->m_fs_e == who_e) return(EDEADLK);

  r = tll_lock(&vmp->m_lock, initial_locktype);

  if (r == EBUSY) return(r);

  if (initial_locktype != locktype) {
	upgrade_vmnt_lock(vmp);
  }

#if LOCK_DEBUG
  if (locktype == VMNT_READ)
	fp->fp_vmnt_rdlocks++;
#endif

  return(OK);
}

/*===========================================================================*
 *                             vmnt_unmap_by_endpoint			     *
 *===========================================================================*/
void vmnt_unmap_by_endpt(endpoint_t proc_e)
{
/* The file server is gone. Free all of its mounts before the first
 * put_vnode(): this can wait, and a mount point can be a file of the server.
 */
  struct vmnt *vmp;
  struct vnode **vnodes;
  int i, n = 0, nmounts = 0;

  if (find_fs(proc_e) == NULL) return;

  /* Each mount has at most two vnodes to put: the mount point and the root. */
  (void) thread_exclusive();	/* malloc() */
  for (vmp = &vmnt[0]; vmp < vmnt_end; vmp++)
	if (vmp->m_fs_e == proc_e) nmounts++;
  if (nmounts == 0) return;
  if ((vnodes = malloc(2 * nmounts * sizeof(vnodes[0]))) == NULL)
	panic("no memory for the vnodes of %d mounts", nmounts);

  while ((vmp = find_fs(proc_e)) != NULL) {
	/* Else a mount or unmount is in progress, and it frees the device. */
	assert(n + 2 <= 2 * nmounts);
	if (vmp->m_flags & VMNT_CANSTAT) free_nonedev(vmp->m_dev);
	mark_vmnt_free(vmp);
	fs_cancel(vmp);
	/* A mount that was not complete has no vnodes. An unmount in
	 * progress keeps the root node: it resets the root node itself.
	 */
	if (vmp->m_mounted_on != NULL) vnodes[n++] = vmp->m_mounted_on;
	vmp->m_mounted_on = NULL;
	if (vmp->m_root_node != NULL && (vmp->m_flags & VMNT_CANSTAT)) {
		vnodes[n++] = vmp->m_root_node;
		vmp->m_root_node = NULL;
	}
  }
  invalidate_filp_by_endpt(proc_e);
  for (i = 0; i < n; i++)
	put_vnode(vnodes[i]);
  free(vnodes);
}

/*===========================================================================*
 *                             unlock_vmnt				     *
 *===========================================================================*/
void unlock_vmnt(struct vmnt *vmp)
{
/* Unlock 'vmp'. A lookup with a read-only vmnt lock gives NULL as its vmnt
 * if it gave the lock back before it waited for a vnode (advance()): then
 * there is nothing to unlock.
 */
  if (vmp == NULL) return;
  ASSERTVMP(vmp);

#if LOCK_DEBUG
  /* Decrease read-only lock counter when not locked as VMNT_WRITE or
   * VMNT_EXCL */
  if (!tll_locked_by_me(&vmp->m_lock))
	fp->fp_vmnt_rdlocks--;
#endif

  tll_unlock(&vmp->m_lock);

#if LOCK_DEBUG
  assert(!tll_locked_by_me(&vmp->m_lock));
#endif

}

/*===========================================================================*
 *                             downgrade_vmnt_lock			     *
 *===========================================================================*/
void downgrade_vmnt_lock(struct vmnt *vmp)
{
  ASSERTVMP(vmp);
  tll_downgrade(&vmp->m_lock);

#if LOCK_DEBUG
  /* If we're no longer the owner of a lock, we downgraded to VMNT_READ */
  if (!tll_locked_by_me(&vmp->m_lock)) {
	fp->fp_vmnt_rdlocks++;
  }
#endif
}

/*===========================================================================*
 *                             upgrade_vmnt_lock			     *
 *===========================================================================*/
void upgrade_vmnt_lock(struct vmnt *vmp)
{
  ASSERTVMP(vmp);
  tll_upgrade(&vmp->m_lock);
}

/*===========================================================================*
 *                             fetch_vmnt_paths				     *
 *===========================================================================*/
void fetch_vmnt_paths(void)
{
  struct vmnt *vmp;
  struct vnode *cur_wd;
  char orig_path[PATH_MAX];

  cur_wd = fp->fp_wd;

  for (vmp = &vmnt[0]; vmp < &vmnt[nr_mnts]; vmp++) {
	if (vmp->m_dev == NO_DEV)
		continue;
	if (vmp->m_fs_e == PFS_PROC_NR)
		continue;

	strlcpy(orig_path, vmp->m_mount_path, PATH_MAX);

	/* Find canonical path */
	if (canonical_path(vmp->m_mount_path, fp) != OK) {
		/* We failed to find it (moved somewhere else?). Let's try
		 * again by starting at the node on which we are mounted:
		 * pretend that node is our working directory and look for the
		 * canonical path of the relative path to the mount point
		 * (which should be in our 'working directory').
		 */
		char *mp;
		int len;

		fp->fp_wd = vmp->m_mounted_on;	/* Change our working dir */

		/* Isolate the mount point name of the full path */
		len = strlen(vmp->m_mount_path);
		if (vmp->m_mount_path[len - 1] == '/') {
			vmp->m_mount_path[len - 1] = '\0';
		}
		mp = strrchr(vmp->m_mount_path, '/');
		strlcpy(vmp->m_mount_path, mp+1, NAME_MAX+1);

		if (canonical_path(vmp->m_mount_path, fp) != OK) {
			/* Our second try failed too. Maybe an FS has crashed
			 * and we're missing part of the tree. Revert path.
			 */
			strlcpy(vmp->m_mount_path, orig_path, PATH_MAX);
		}
		fp->fp_wd = cur_wd;		/* Revert working dir */
	}
  }
}
