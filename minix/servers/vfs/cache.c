/* This file contains the name cache and the attribute cache. With them,
 * stat(2), lstat(2) and fstat(2) of a file that VFS knows do not go to the file
 * system.
 *
 * The name cache has the inode of an entry of a directory. The attribute cache
 * has the 'struct stat' of an inode, or only its type, owner and permissions,
 * which are sufficient to search a directory. The entries are keys only: they
 * have no vnode and no reference in the file system. The caches have only names
 * that exist.
 *
 * VFS uses the caches only for a file system with RES_CACHE: its names and
 * attributes change only with the requests of VFS. Each request that changes
 * them goes through cache_change() or cache_unname() (request.c).
 *
 * A reply of the file system can be older than a change that another thread
 * makes at the same time. Thus the caches have a time, which is the count of
 * starts and ends of changes. A thread takes the time before its request, and
 * the reply goes into the cache only if the time is the same and no change is
 * in progress. There is a time for each set of the attribute cache, for changes
 * of one inode, and a time for the names, for changes that remove names or
 * change permissions.
 *
 * The entry points are:
 *
 *  cache_stat - find the attributes of a path with the caches only
 *  cache_get_attr - get the attributes of an inode
 *  cache_attr_time, cache_put_attr - keep the attributes of an inode
 *  cache_name_time, cache_put_name - keep a name
 *  cache_change - start or end a change of inodes
 *  cache_unname - start or end a request that removes names
 *  cache_flush - forget a file system
 */

#include "fs.h"
#include "vnode.h"
#include "vmnt.h"
#include "file.h"
#include "path.h"
#include "threads.h"
#include <minix/vfsif.h>
#include <assert.h>
#include <string.h>
#include <sys/stat.h>

#define WAYS		4		/* entries of one set */
#define ATTR_SETS	512
#define NAME_SETS	1024
#define CACHE_NAME_MAX	39		/* longer names are not in the cache */

struct attr {
  endpoint_t a_fs_e;			/* file system; NONE: free */
  int a_all;				/* FALSE: only mode, uid and gid */
  ino_t a_ino;
  struct stat a_st;
};

static struct attr_set {
  unsigned as_time;			/* count of starts and ends of changes */
  int as_changes;			/* changes in progress */
  unsigned as_next;			/* the entry to replace next */
  struct attr as_attr[WAYS];
} attrs[ATTR_SETS];

struct name {
  endpoint_t n_fs_e;			/* file system; NONE: free */
  ino_t n_dir;
  ino_t n_ino;
  char n_name[CACHE_NAME_MAX + 1];
};

static struct name_set {
  unsigned ns_next;			/* the entry to replace next */
  struct name ns_name[WAYS];
} names[NAME_SETS];

static unsigned name_time;		/* as as_time, for the names */
static int name_changes;

/* All of the state above, in shared mode (threads.h). */
static volatile int cache_busy;

#define ATTR_SET(fs_e, ino) \
	(&attrs[((unsigned) (ino) ^ (unsigned) (fs_e) * 31) % ATTR_SETS])

/*===========================================================================*
 *				init_cache				     *
 *===========================================================================*/
void init_cache(void)
{
  int i, j;

  for (i = 0; i < ATTR_SETS; i++)
	for (j = 0; j < WAYS; j++)
		attrs[i].as_attr[j].a_fs_e = NONE;
  for (i = 0; i < NAME_SETS; i++)
	for (j = 0; j < WAYS; j++)
		names[i].ns_name[j].n_fs_e = NONE;
}

/*===========================================================================*
 *				cache_usable				     *
 *===========================================================================*/
int cache_usable(endpoint_t fs_e, ino_t ino)
{
/* Does the file system of the inode permit VFS to keep its names and attributes? */
  struct vmnt *vmp = find_vmnt(fs_e, ino);

  return(vmp != NULL && (vmp->m_fs_flags & RES_CACHE));
}

/*===========================================================================*
 *				find_attr				     *
 *===========================================================================*/
static struct attr *find_attr(endpoint_t fs_e, ino_t ino)
{
  struct attr_set *as = ATTR_SET(fs_e, ino);
  int i;

  for (i = 0; i < WAYS; i++)
	if (as->as_attr[i].a_ino == ino && as->as_attr[i].a_fs_e == fs_e)
		return(&as->as_attr[i]);
  return(NULL);
}

/*===========================================================================*
 *				new_attr				     *
 *===========================================================================*/
static struct attr *new_attr(endpoint_t fs_e, ino_t ino)
{
/* Give the entry of the inode; if there is none, make one. */
  struct attr_set *as = ATTR_SET(fs_e, ino);
  struct attr *ap;
  int i;

  if ((ap = find_attr(fs_e, ino)) != NULL)
	return(ap);
  for (i = 0; i < WAYS && as->as_attr[i].a_fs_e != NONE; i++)
	;
  if (i == WAYS)
	i = as->as_next++ % WAYS;
  ap = &as->as_attr[i];
  ap->a_fs_e = fs_e;
  ap->a_ino = ino;
  ap->a_all = FALSE;
  return(ap);
}

/*===========================================================================*
 *				find_name				     *
 *===========================================================================*/
static struct name_set *name_set(endpoint_t fs_e, ino_t dir, const char *name)
{
  unsigned h = (unsigned) dir * 31 ^ (unsigned) fs_e;

  while (*name != '\0')
	h = h * 33 ^ (unsigned char) *name++;
  return(&names[(h ^ h >> 15) % NAME_SETS]);
}

static struct name *find_name(endpoint_t fs_e, ino_t dir, const char *name)
{
  struct name_set *ns = name_set(fs_e, dir, name);
  struct name *np;

  for (np = &ns->ns_name[0]; np < &ns->ns_name[WAYS]; np++)
	if (np->n_dir == dir && np->n_fs_e == fs_e &&
	    strcmp(np->n_name, name) == 0)
		return(np);
  return(NULL);
}

/*===========================================================================*
 *				can_search				     *
 *===========================================================================*/
static int can_search(struct fproc *rfp, mode_t mode, uid_t uid, gid_t gid)
{
/* Can the process search this directory? This is the check that a file system
 * does for each directory of a path (access_as_dir() in libfsdriver).
 */
  mode_t mask;

  if (!S_ISDIR(mode))
	return(FALSE);
  if (rfp->fp_effuid == SU_UID)
	return(TRUE);
  if (rfp->fp_effuid == uid)
	mask = S_IXUSR;
  else if (rfp->fp_effgid == gid || in_group(rfp, gid) == OK)
	mask = S_IXGRP;
  else
	mask = S_IXOTH;
  return((mode & mask) != 0);
}

/*===========================================================================*
 *				mounted_root				     *
 *===========================================================================*/
static struct vnode *mounted_root(endpoint_t fs_e, ino_t ino)
{
/* Give the root of the file system that is mounted on the inode, or NULL. */
  struct vmnt *vmp;

  for (vmp = &vmnt[0]; vmp < vmnt_end; vmp++)
	if (vmp->m_dev != NO_DEV && vmp->m_mounted_on != NULL &&
	    vmp->m_mounted_on->v_inode_nr == ino &&
	    vmp->m_mounted_on->v_fs_e == fs_e)
		return(vmp->m_root_node);
  return(NULL);
}

/*===========================================================================*
 *				walk					     *
 *===========================================================================*/
static int walk(struct vnode *start, const char *path, int ret_symlink,
	struct fproc *rfp, struct stat *st)
{
/* Do the work of cache_stat(). The caller has 'cache_busy'. */
  char name[CACHE_NAME_MAX + 1];
  struct vnode *root;
  struct attr *ap;
  struct name *np;
  endpoint_t fs_e = start->v_fs_e;
  ino_t ino = start->v_inode_nr;
  mode_t mode = start->v_mode;
  uid_t uid = start->v_uid;
  gid_t gid = start->v_gid;
  size_t len;

  while (*path != '\0') {
	if (!can_search(rfp, mode, uid, gid))
		return(FALSE);
	while (*path == '/')
		path++;
	len = strcspn(path, "/");
	if (len == 0 || (len == 1 && path[0] == '.')) {
		path += len;		/* the directory itself */
		continue;
	}
	if (len > CACHE_NAME_MAX || (len == 2 && strncmp(path, "..", 2) == 0))
		return(FALSE);
	memcpy(name, path, len);
	name[len] = '\0';
	path += len;

	if ((np = find_name(fs_e, ino, name)) == NULL)
		return(FALSE);
	ino = np->n_ino;
	if ((root = mounted_root(fs_e, ino)) != NULL) {
		fs_e = root->v_fs_e;
		ino = root->v_inode_nr;
		mode = root->v_mode;
		uid = root->v_uid;
		gid = root->v_gid;
		continue;
	}
	if ((ap = find_attr(fs_e, ino)) == NULL)
		return(FALSE);
	mode = ap->a_st.st_mode;
	uid = ap->a_st.st_uid;
	gid = ap->a_st.st_gid;
	if (S_ISLNK(mode) && (*path != '\0' || !ret_symlink))
		return(FALSE);
  }

  if ((ap = find_attr(fs_e, ino)) == NULL || !ap->a_all)
	return(FALSE);
  *st = ap->a_st;
  return(TRUE);
}

/*===========================================================================*
 *				cache_stat				     *
 *===========================================================================*/
int cache_stat(struct vnode *start, const char *path, int ret_symlink,
	struct fproc *rfp, struct stat *st)
{
/* Find the attributes of the file 'path', relative to the directory 'start',
 * with the caches only. Return FALSE if this is not possible: the file system
 * then does the lookup, and it finds each error.
 */
  int found;

  if (path[0] == '\0' || start == NULL)
	return(FALSE);
  busy_enter(&cache_busy);
  found = walk(start, path, ret_symlink, rfp, st);
  busy_leave(&cache_busy);
  return(found);
}

/*===========================================================================*
 *				cache_get_attr				     *
 *===========================================================================*/
int cache_get_attr(endpoint_t fs_e, ino_t ino, struct stat *st)
{
/* Get the attributes of an inode. Return FALSE if they are not here. */
  struct attr *ap;
  int found;

  busy_enter(&cache_busy);
  ap = find_attr(fs_e, ino);
  if ((found = (ap != NULL && ap->a_all)))
	*st = ap->a_st;
  busy_leave(&cache_busy);
  return(found);
}

/*===========================================================================*
 *				cache_attr_time				     *
 *===========================================================================*/
void cache_attr_time(endpoint_t fs_e, ino_t ino, struct cache_time *t)
{
/* Take the time before a request for the attributes of an inode. */
  busy_enter(&cache_busy);
  t->ct_attr = ATTR_SET(fs_e, ino)->as_time;
  t->ct_name = name_time;
  busy_leave(&cache_busy);
}

/*===========================================================================*
 *				cache_put_attr				     *
 *===========================================================================*/
void cache_put_attr(endpoint_t fs_e, ino_t ino, const struct stat *st,
	const struct cache_time *t)
{
/* Keep the attributes that a file system gave for a request after the time
 * 't'. An inode without a name is not kept: the file system gives its number to
 * a new file after the last close.
 */
  struct attr_set *as = ATTR_SET(fs_e, ino);
  struct attr *ap;

  if (st->st_nlink == 0)
	return;
  busy_enter(&cache_busy);
  if (as->as_changes == 0 && as->as_time == t->ct_attr &&
      name_changes == 0 && name_time == t->ct_name) {
	ap = new_attr(fs_e, ino);
	ap->a_st = *st;
	ap->a_all = TRUE;
  }
  busy_leave(&cache_busy);
}

/*===========================================================================*
 *				cache_name_time				     *
 *===========================================================================*/
void cache_name_time(struct cache_time *t)
{
/* Take the time before a request that gives names. */
  busy_enter(&cache_busy);
  t->ct_attr = 0;
  t->ct_name = name_time;
  busy_leave(&cache_busy);
}

/*===========================================================================*
 *				cache_put_name				     *
 *===========================================================================*/
void cache_put_name(endpoint_t fs_e, ino_t dir, const char *name, size_t len,
	const struct node_details *node, const struct cache_time *t)
{
/* Keep the name of 'len' characters, which a file system gave for a request
 * after the time 't': it is the inode 'node' in directory 'dir'.
 */
  char s[CACHE_NAME_MAX + 1];
  struct name_set *ns;
  struct name *np;
  struct attr *ap;
  int i;

  if (len == 0 || len > CACHE_NAME_MAX)
	return;
  memcpy(s, name, len);
  s[len] = '\0';

  busy_enter(&cache_busy);
  if (name_changes == 0 && name_time == t->ct_name) {
	if ((np = find_name(fs_e, dir, s)) == NULL) {
		ns = name_set(fs_e, dir, s);
		for (i = 0; i < WAYS && ns->ns_name[i].n_fs_e != NONE; i++)
			;
		if (i == WAYS)
			i = ns->ns_next++ % WAYS;
		np = &ns->ns_name[i];
		np->n_fs_e = fs_e;
		np->n_dir = dir;
		strlcpy(np->n_name, s, sizeof(np->n_name));
	}
	np->n_ino = node->inode_nr;
	ap = new_attr(fs_e, node->inode_nr);
	if (!ap->a_all) {
		ap->a_st.st_mode = node->fmode;
		ap->a_st.st_uid = node->uid;
		ap->a_st.st_gid = node->gid;
	}
  }
  busy_leave(&cache_busy);
}

/*===========================================================================*
 *				change_attr				     *
 *===========================================================================*/
static void change_attr(endpoint_t fs_e, ino_t ino, int start)
{
/* Start or end a change of the inode; 0 is no inode. */
  struct attr_set *as;
  struct attr *ap;

  if (ino == 0)
	return;
  as = ATTR_SET(fs_e, ino);
  as->as_time++;
  as->as_changes += (start ? 1 : -1);
  assert(as->as_changes >= 0);
  if ((ap = find_attr(fs_e, ino)) != NULL)
	ap->a_all = FALSE;
}

/*===========================================================================*
 *				change_names				     *
 *===========================================================================*/
static void change_names(int start)
{
  name_time++;
  name_changes += (start ? 1 : -1);
  assert(name_changes >= 0);
}

/*===========================================================================*
 *				cache_change				     *
 *===========================================================================*/
void cache_change(endpoint_t fs_e, ino_t ino, ino_t ino2, int perm, int start)
{
/* Start or end a request that changes the attributes of one or two inodes.
 * 'perm' tells that it changes the owner or the permissions.
 */
  struct attr *ap;

  busy_enter(&cache_busy);
  change_attr(fs_e, ino, start);
  change_attr(fs_e, ino2, start);
  if (perm) {
	change_names(start);
	if ((ap = find_attr(fs_e, ino)) != NULL)
		ap->a_fs_e = NONE;
  }
  busy_leave(&cache_busy);
}

/*===========================================================================*
 *				cache_unname				     *
 *===========================================================================*/
void cache_unname(endpoint_t fs_e, ino_t dir, const char *name, int start)
{
/* Start or end a request that removes a name, or gives it to another file. The
 * request also changes the link count of the file. If the name is not in the
 * cache, the file is not known: then forget all attributes of the file system.
 */
  struct attr *ap;
  struct name *np;
  int i;

  busy_enter(&cache_busy);
  change_attr(fs_e, dir, start);
  change_names(start);
  if (start) {
	if ((np = find_name(fs_e, dir, name)) != NULL) {
		if ((ap = find_attr(fs_e, np->n_ino)) != NULL)
			ap->a_fs_e = NONE;
		np->n_fs_e = NONE;
	} else {
		for (i = 0; i < ATTR_SETS * WAYS; i++) {
			ap = &attrs[i / WAYS].as_attr[i % WAYS];
			if (ap->a_fs_e == fs_e)
				ap->a_all = FALSE;
		}
	}
  }
  busy_leave(&cache_busy);
}

/*===========================================================================*
 *				cache_flush				     *
 *===========================================================================*/
void cache_flush(endpoint_t fs_e)
{
/* Forget all names and attributes of a file system. */
  int i;

  busy_enter(&cache_busy);
  name_time++;
  for (i = 0; i < ATTR_SETS * WAYS; i++)
	if (attrs[i / WAYS].as_attr[i % WAYS].a_fs_e == fs_e)
		attrs[i / WAYS].as_attr[i % WAYS].a_fs_e = NONE;
  for (i = 0; i < NAME_SETS * WAYS; i++)
	if (names[i / WAYS].ns_name[i % WAYS].n_fs_e == fs_e)
		names[i / WAYS].ns_name[i % WAYS].n_fs_e = NONE;
  busy_leave(&cache_busy);
}
