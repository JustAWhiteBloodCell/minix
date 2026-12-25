/* This file contains inotify(7): the inotify descriptors, their watches and
 * their events.
 *
 * The entry points into this file are
 *   do_inotify:		perform the VFS_INOTIFY system call
 *   inotify_read:		read(2) of an inotify descriptor
 *   inotify_select:		the select operations of an inotify descriptor
 *   inotify_close:		the last close of an inotify descriptor
 *   inotify_wanted:		tell if a watch exists
 *   inotify_vnode:		an event of a file
 *   inotify_entry:		an event of an entry of a directory
 *   inotify_removed:		a file lost its last link
 *   inotify_open:		a file is open
 *   inotify_file:		an event of an open file
 *   inotify_filp_close:	the last close of an open file
 *   inotify_unmount:		a file system unmounts
 *   init_inotify:		allocate the tables at the start
 *
 * An inotify descriptor is a filp with a character special vnode of PFS
 * that has no device, as a kqueue is; 'filp_inotify' tells that the filp is
 * an inotify descriptor. A watch keeps a reference to the vnode of its
 * file, as an open file does. 'v_inotify' of a vnode counts its watches, so
 * that the VFS calls see at once if an event has a reader.
 *
 * The events of the entries of a watched directory have the name of the
 * entry. VFS knows the name of a file only from the path of a call: an open
 * of a file in a watched directory keeps the directory and the name with
 * the filp (filp_in_parent), for the events of the open file (IN_MODIFY,
 * IN_CLOSE_WRITE, ...). A call with a path and no descriptor (chmod(2),
 * truncate(2), utimes(2)) gives its events to the watches of the file only.
 *
 * The events of an inotify descriptor are in a buffer, in the format that
 * read(2) gives. An event that is the same as the last event in the buffer
 * is not added again. When the buffer is full, one IN_Q_OVERFLOW event
 * tells that events were lost.
 *
 * A read(2) that must wait suspends with FP_BLOCKED_ON_INOTIFY. A new event
 * revives the reader, and the read runs again.
 *
 * A VFS call in shared mode can make events: the functions that change the
 * state of this file take exclusive mode first.
 *
 * VFS allocates the tables of descriptors, watches and directory entries at
 * the start (init_inotify()), with the sizes of boot parameters. A new
 * watch is the free one with the lowest index, and no watch at or above
 * 'watch_top' was ever in use: a search of the watches stops there.
 * A descriptor allocates its buffer of events when it opens.
 */

#include "fs.h"
#include <sys/inotify.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <minix/callnr.h>
#include "file.h"
#include "path.h"
#include "vnode.h"
#include "vmnt.h"

#define IN_QSIZE	16384	/* bytes of events of a descriptor */
#define IN_NAMESIZE(len) (((len) + 1 + 3) & ~3)	/* name, NUL, padding */
#define IN_EVSIZE	sizeof(struct inotify_event)
#define IN_LAST_NONE	((size_t) -1)

#define IN_ENTRY_EVENTS	(IN_CREATE | IN_DELETE | IN_MOVED_FROM | IN_MOVED_TO)
#define IN_ADD_FLAGS	(IN_ONLYDIR | IN_DONT_FOLLOW | IN_EXCL_UNLINK | \
			 IN_MASK_CREATE | IN_MASK_ADD | IN_ONESHOT)

struct inotify {
  int in_in_use;
  struct filp *in_filp;
  int in_next_wd;		/* the number of the next watch */
  size_t in_len;		/* the bytes of events in 'in_q' */
  size_t in_last;		/* the offset of the last event, or none */
  int in_overflow;		/* IN_Q_OVERFLOW is in the buffer */
  char *in_q;			/* the events, IN_QSIZE bytes */
};

struct in_watch {
  int w_in_use;
  struct inotify *w_in;
  int w_wd;
  struct vnode *w_vp;		/* the watched file, with a reference */
  uint32_t w_mask;		/* IN_* events and IN_ONESHOT */
};

struct in_parent {
  int p_refs;			/* the filps that use it */
  struct vnode *p_dirp;		/* the directory, with a reference */
  char p_name[NAME_MAX + 1];	/* the entry of the file in 'p_dirp' */
};

static struct inotify *inotifies;
static int nr_inotify;
static struct in_watch *watches;
static int nr_in_watches, watch_top;
static struct in_parent *parents;
static int nr_in_parents;
static int nr_watches;		/* watches in use */
static uint32_t next_cookie;	/* the cookie of the next rename */

static void watch_drop(struct in_watch *w);

/*===========================================================================*
 *				inotify_wanted				     *
 *===========================================================================*/
int inotify_wanted(void)
{
/* Tell if a watch exists. The VFS calls use this to skip work. */

  return(nr_watches > 0);
}

/*===========================================================================*
 *				inotify_wake				     *
 *===========================================================================*/
static void inotify_wake(struct inotify *in)
{
/* Inotify descriptor 'in' has new events or closes: let its readers run
 * again, and tell the select calls. This function MUST NOT block its
 * calling thread.
 */
  struct fproc *rfp;
  struct filp *f;

  for (rfp = &fproc[0]; rfp < &fproc[NR_PROCS]; rfp++) {
	if (rfp->fp_pid == PID_FREE ||
	    rfp->fp_blocked_on != FP_BLOCKED_ON_INOTIFY ||
	    (rfp->fp_flags & FP_REVIVED))
		continue;
	f = fdt_filp(rfp->fp_fdt, rfp->fp_inotify.fd);
	if (f == NULL || f == in->in_filp)
		revive(rfp->fp_endpoint, 0);
  }

  select_callback(in->in_filp, SEL_RD);
}

/*===========================================================================*
 *				queue_event				     *
 *===========================================================================*/
static void queue_event(struct inotify *in, int wd, uint32_t mask,
	uint32_t cookie, const char *name)
{
/* Add an event to the buffer of 'in'. This function MUST NOT block its
 * calling thread.
 */
  struct inotify_event ev;
  size_t namelen, len;

  namelen = (name != NULL) ? strlen(name) : 0;
  len = (name != NULL) ? IN_NAMESIZE(namelen) : 0;

  memset(&ev, 0, sizeof(ev));
  ev.wd = wd;
  ev.mask = mask;
  ev.cookie = cookie;
  ev.len = (uint32_t) len;

  /* The same event as the last one adds nothing. */
  if (in->in_last != IN_LAST_NONE &&
      memcmp(&in->in_q[in->in_last], &ev, IN_EVSIZE) == 0 &&
      (len == 0 || strcmp(&in->in_q[in->in_last + IN_EVSIZE], name) == 0))
	return;

  /* The buffer keeps space for one IN_Q_OVERFLOW event. */
  if (in->in_len + IN_EVSIZE + len > IN_QSIZE - IN_EVSIZE) {
	if (in->in_overflow) return;
	in->in_overflow = TRUE;
	memset(&ev, 0, sizeof(ev));
	ev.wd = -1;
	ev.mask = IN_Q_OVERFLOW;
	len = 0;
  }

  in->in_last = in->in_len;
  memcpy(&in->in_q[in->in_len], &ev, IN_EVSIZE);
  in->in_len += IN_EVSIZE;
  if (len > 0) {
	memset(&in->in_q[in->in_len], 0, len);
	memcpy(&in->in_q[in->in_len], name, namelen);
	in->in_len += len;
  }

  inotify_wake(in);
}

/*===========================================================================*
 *				watch_hit				     *
 *===========================================================================*/
static void watch_hit(struct in_watch *w, uint32_t mask, uint32_t flags,
	uint32_t cookie, const char *name)
{
/* Give event 'mask' to watch 'w' if the watch wants it. 'flags' are the
 * flags of the event (IN_ISDIR). This function MUST NOT block its calling
 * thread: the caller has a reference to the vnode of the watch.
 */

  if ((mask &= w->w_mask) == 0) return;

  queue_event(w->w_in, w->w_wd, mask | flags, cookie, name);
  if (w->w_mask & IN_ONESHOT) {
	queue_event(w->w_in, w->w_wd, IN_IGNORED, 0, NULL);
	watch_drop(w);
  }
}

/*===========================================================================*
 *				watch_drop				     *
 *===========================================================================*/
static void watch_drop(struct in_watch *w)
{
/* Remove watch 'w'. The vnode loses the reference of the watch: if it is
 * the last reference, put_vnode() can block.
 */
  struct vnode *vp = w->w_vp;

  w->w_in_use = FALSE;
  w->w_vp = NULL;
  vp->v_inotify--;
  nr_watches--;
  put_vnode(vp);
}

/*===========================================================================*
 *				vnode_flags				     *
 *===========================================================================*/
static uint32_t vnode_flags(const struct vnode *vp)
{
/* Give the flags of the events of file 'vp'. */

  return((vp != NULL && S_ISDIR(vp->v_mode)) ? IN_ISDIR : 0);
}

/*===========================================================================*
 *				inotify_vnode				     *
 *===========================================================================*/
void inotify_vnode(struct vnode *vp, uint32_t mask)
{
/* Event 'mask' happened to file 'vp': give it to the watches of the file.
 * The caller has a reference to 'vp'.
 */
  struct in_watch *w;

  if (vp == NULL || nr_watches == 0 || vp->v_inotify == 0) return;
  (void) thread_exclusive();

  for (w = &watches[0]; w < &watches[watch_top]; w++)
	if (w->w_in_use && w->w_vp == vp)
		watch_hit(w, mask, vnode_flags(vp), 0, NULL);
}

/*===========================================================================*
 *				inotify_entry				     *
 *===========================================================================*/
void inotify_entry(struct vnode *dirp, const char *name, uint32_t mask,
	uint32_t flags, uint32_t cookie)
{
/* Event 'mask' happened to entry 'name' of directory 'dirp': give it to
 * the watches of the directory. 'flags' are the flags of the event
 * (IN_ISDIR). The caller has a reference to 'dirp'.
 */
  struct in_watch *w;
  const char *p;

  if (dirp == NULL || nr_watches == 0 || dirp->v_inotify == 0) return;
  (void) thread_exclusive();

  /* The event has the last component of a path. */
  if ((p = strrchr(name, '/')) != NULL) name = p + 1;

  for (w = &watches[0]; w < &watches[watch_top]; w++)
	if (w->w_in_use && w->w_vp == dirp)
		watch_hit(w, mask, flags, cookie, name);
}

/*===========================================================================*
 *				inotify_cookie				     *
 *===========================================================================*/
uint32_t inotify_cookie(void)
{
/* Give the cookie of the two events of a rename. */

  if (++next_cookie == 0) next_cookie = 1;
  return(next_cookie);
}

/*===========================================================================*
 *				inotify_removed				     *
 *===========================================================================*/
void inotify_removed(struct vnode *vp)
{
/* File 'vp' lost its last link: tell its watches, and remove them. The
 * caller has a reference to 'vp', thus put_vnode() does not block.
 */
  struct in_watch *w;

  if (vp == NULL || nr_watches == 0 || vp->v_inotify == 0) return;
  (void) thread_exclusive();

  for (w = &watches[0]; w < &watches[watch_top]; w++) {
	if (!w->w_in_use || w->w_vp != vp) continue;
	if (w->w_mask & IN_DELETE_SELF)
		queue_event(w->w_in, w->w_wd, IN_DELETE_SELF, 0, NULL);
	queue_event(w->w_in, w->w_wd, IN_IGNORED, 0, NULL);
	watch_drop(w);
  }
}

/*===========================================================================*
 *				inotify_unlinked			     *
 *===========================================================================*/
void inotify_unlinked(struct vnode *vp)
{
/* An entry of file 'vp' is removed. If it was the last link, the file is
 * removed; else its link count changed. The caller has a reference to 'vp'
 * and no lock on it.
 */
  struct stat st;

  if (vp == NULL || nr_watches == 0 || vp->v_inotify == 0) return;

  if (S_ISDIR(vp->v_mode) ||
      req_stat_self(vp->v_fs_e, vp->v_inode_nr, &st) != OK ||
      st.st_nlink == 0)
	inotify_removed(vp);
  else
	inotify_vnode(vp, IN_ATTRIB);
}

/*===========================================================================*
 *				parent_put				     *
 *===========================================================================*/
static void parent_put(struct in_parent *p)
{
/* A filp stops to use the directory entry 'p'. put_vnode() can block, and
 * then inotify_open() can take the free entry: thus clear it first.
 */
  struct vnode *dirp;

  if (--p->p_refs > 0) return;
  dirp = p->p_dirp;
  p->p_dirp = NULL;
  put_vnode(dirp);
}

/*===========================================================================*
 *				inotify_open				     *
 *===========================================================================*/
void inotify_open(struct filp *f, const char *path)
{
/* Open file 'f' has the path 'path', as the open call gave it. If the
 * directory of the file has a watch, keep the directory and the name for
 * the events of the open file. Give IN_OPEN. The caller has no locks.
 */
  char fullpath[PATH_MAX];
  struct lookup resolve;
  struct vnode *dirp;
  struct vmnt *vmp;
  struct in_parent *p;

  if (nr_watches == 0) return;

  strlcpy(fullpath, path, sizeof(fullpath));
  lookup_init(&resolve, fullpath, PATH_NOFLAGS, &vmp, &dirp);
  resolve.l_vmnt_lock = VMNT_READ;
  resolve.l_vnode_lock = VNODE_READ;
  if ((dirp = last_dir(&resolve, fp)) == NULL)
	return;
  unlock_vnode(dirp);
  if (vmp != NULL) unlock_vmnt(vmp);

  (void) thread_exclusive();

  if (dirp->v_inotify > 0 && f->filp_count > 0 &&
      f->filp_in_parent == NULL && strlen(fullpath) <= NAME_MAX &&
      strchr(fullpath, '/') == NULL) {
	for (p = &parents[0]; p < &parents[nr_in_parents]; p++)
		if (p->p_refs == 0)
			break;
	if (p < &parents[nr_in_parents]) {
		p->p_refs = 1;
		p->p_dirp = dirp;
		strlcpy(p->p_name, fullpath, sizeof(p->p_name));
		f->filp_in_parent = p;
		dirp = NULL;	/* the entry keeps the reference */
	}
  }

  inotify_file(f, IN_OPEN);
  if (dirp != NULL) put_vnode(dirp);
}

/*===========================================================================*
 *				inotify_file				     *
 *===========================================================================*/
void inotify_file(struct filp *f, uint32_t mask)
{
/* Event 'mask' happened to open file 'f': give it to the watches of the
 * file, and to the watches of its directory with its name.
 */
  struct in_parent *p = f->filp_in_parent;
  struct vnode *vp = f->filp_vno;

  if (nr_watches == 0 || vp == NULL) return;
  inotify_vnode(vp, mask);
  if (p != NULL)
	inotify_entry(p->p_dirp, p->p_name, mask, vnode_flags(vp), 0);
}

/*===========================================================================*
 *				inotify_filp_close			     *
 *===========================================================================*/
void inotify_filp_close(struct filp *f)
{
/* The last file descriptor of open file 'f' closes. Give IN_CLOSE_WRITE or
 * IN_CLOSE_NOWRITE, and let the directory entry go.
 */
  struct in_parent *p = f->filp_in_parent;

  if (nr_watches > 0 && f->filp_vno != NULL && f->filp_inotify == NULL &&
      f->filp_kqueue == NULL)
	inotify_file(f, (f->filp_mode & W_BIT) ? IN_CLOSE_WRITE :
	    IN_CLOSE_NOWRITE);

  if (p != NULL) {
	(void) thread_exclusive();
	f->filp_in_parent = NULL;
	parent_put(p);
  }
}

/*===========================================================================*
 *				inotify_unmount				     *
 *===========================================================================*/
void inotify_unmount(struct vmnt *vmp)
{
/* File system 'vmp' unmounts: remove the watches of its files and the
 * directory entries of open files in it, so that they do not keep it busy.
 */
  struct in_watch *w;
  struct in_parent *p;
  struct filp *f;

  if (nr_watches == 0) return;
  (void) thread_exclusive();

  for (f = &filp[0]; f < &filp[filp_top]; f++) {
	if (f->filp_count == 0 || (p = f->filp_in_parent) == NULL ||
	    p->p_dirp->v_vmnt != vmp)
		continue;
	f->filp_in_parent = NULL;
	parent_put(p);
  }

  for (w = &watches[0]; w < &watches[watch_top]; w++) {
	if (!w->w_in_use || w->w_vp->v_vmnt != vmp) continue;
	queue_event(w->w_in, w->w_wd, IN_UNMOUNT, 0, NULL);
	queue_event(w->w_in, w->w_wd, IN_IGNORED, 0, NULL);
	watch_drop(w);
  }
}

/*===========================================================================*
 *				inotify_get				     *
 *===========================================================================*/
static struct inotify *inotify_get(int fd)
{
/* Give the inotify descriptor of file descriptor 'fd' of the caller, or
 * NULL with 'err_code' set.
 */
  struct filp *f;

  if ((f = get_filp(fd, VNODE_NONE)) == NULL)
	return(NULL);
  if (f->filp_inotify == NULL) {
	err_code = EINVAL;
	return(NULL);
  }
  return(f->filp_inotify);
}

/*===========================================================================*
 *				in_init					     *
 *===========================================================================*/
static int in_init(int flags)
{
/* Make an inotify descriptor, and give its file descriptor. */
  struct inotify *in;
  struct filp *filp;
  char *q;
  int r, fd;

  if (flags & ~(O_CLOEXEC | O_NONBLOCK))
	return(EINVAL);

  (void) thread_exclusive();	/* malloc() */

  for (in = &inotifies[0]; in < &inotifies[nr_inotify]; in++)
	if (!in->in_in_use)
		break;
  if (in >= &inotifies[nr_inotify])
	return(EMFILE);

  if ((q = malloc(IN_QSIZE)) == NULL)
	return(ENOMEM);

  /* get_pfs_fd() can block: take the entry first. */
  in->in_in_use = TRUE;
  if ((r = get_pfs_fd(flags, &fd, &filp)) != OK) {
	in->in_in_use = FALSE;
	free(q);
	return(r);
  }

  in->in_q = q;
  in->in_filp = filp;
  in->in_next_wd = 1;
  in->in_len = 0;
  in->in_last = IN_LAST_NONE;
  in->in_overflow = FALSE;
  filp->filp_inotify = in;

  unlock_filp(filp);	/* this also unlocks the vnode */
  return(fd);
}

/*===========================================================================*
 *				in_add_watch				     *
 *===========================================================================*/
static int in_add_watch(int fd, vir_bytes name, size_t len,
	uint32_t mask)
{
/* Add a watch of the file of path 'name' to inotify descriptor 'fd', or
 * change the watch of the file. Give the number of the watch.
 */
  char fullpath[PATH_MAX];
  struct lookup resolve;
  struct inotify *in;
  struct in_watch *w, *free_w;
  struct vnode *vp;
  struct vmnt *vmp;
  int r;

  /* A watch always gets IN_UNMOUNT, IN_Q_OVERFLOW and IN_IGNORED: the mask
   * can have them, as GIO gives IN_UNMOUNT.
   */
  if ((mask & ~(IN_ALL_EVENTS | IN_ADD_FLAGS | IN_UNMOUNT | IN_Q_OVERFLOW |
      IN_IGNORED)) != 0 || (mask & IN_ALL_EVENTS) == 0 ||
      (mask & (IN_MASK_CREATE | IN_MASK_ADD)) ==
      (IN_MASK_CREATE | IN_MASK_ADD))
	return(EINVAL);

  if ((in = inotify_get(fd)) == NULL)
	return(err_code);

  lookup_init(&resolve, fullpath,
      (mask & IN_DONT_FOLLOW) ? PATH_RET_SYMLINK : PATH_NOFLAGS, &vmp, &vp);
  resolve.l_vmnt_lock = VMNT_READ;
  resolve.l_vnode_lock = VNODE_READ;
  if (fetch_name(name, len, fullpath) != OK)
	return(err_code);
  if ((vp = eat_path(&resolve, fp)) == NULL)
	return(err_code);

  if ((mask & IN_ONLYDIR) && !S_ISDIR(vp->v_mode))
	r = ENOTDIR;
  else
	r = forbidden(fp, vp, R_BIT);
  unlock_vnode(vp);
  if (vmp != NULL) unlock_vmnt(vmp);
  if (r != OK) {
	put_vnode(vp);
	return(r);
  }

  (void) thread_exclusive();

  /* The descriptor can have closed during the lookup. */
  if (!in->in_in_use) {
	put_vnode(vp);
	return(EBADF);
  }

  free_w = NULL;
  for (w = &watches[0]; w < &watches[watch_top]; w++) {
	if (!w->w_in_use) {
		if (free_w == NULL) free_w = w;
		continue;
	}
	if (w->w_in != in || w->w_vp != vp) continue;

	/* Change the watch of the file. */
	put_vnode(vp);		/* the watch has a reference */
	if (mask & IN_MASK_CREATE)
		return(EEXIST);
	if (mask & IN_MASK_ADD)
		w->w_mask |= mask & (IN_ALL_EVENTS | IN_ONESHOT);
	else
		w->w_mask = mask & (IN_ALL_EVENTS | IN_ONESHOT);
	return(w->w_wd);
  }

  if (free_w == NULL && watch_top < nr_in_watches)
	free_w = &watches[watch_top++];
  if (free_w == NULL) {
	put_vnode(vp);
	return(ENOSPC);
  }

  /* The watch keeps the reference of the lookup. */
  w = free_w;
  w->w_in_use = TRUE;
  w->w_in = in;
  w->w_wd = in->in_next_wd++;
  w->w_vp = vp;
  w->w_mask = mask & (IN_ALL_EVENTS | IN_ONESHOT);
  vp->v_inotify++;
  nr_watches++;
  return(w->w_wd);
}

/*===========================================================================*
 *				in_rm_watch				     *
 *===========================================================================*/
static int in_rm_watch(int fd, int wd)
{
/* Remove watch 'wd' of inotify descriptor 'fd'. */
  struct inotify *in;
  struct in_watch *w;

  if ((in = inotify_get(fd)) == NULL)
	return(err_code);

  (void) thread_exclusive();

  for (w = &watches[0]; w < &watches[watch_top]; w++) {
	if (!w->w_in_use || w->w_in != in || w->w_wd != wd) continue;
	queue_event(in, wd, IN_IGNORED, 0, NULL);
	watch_drop(w);
	return(OK);
  }
  return(EINVAL);
}

/*===========================================================================*
 *				do_inotify				     *
 *===========================================================================*/
int do_inotify(void)
{
/* Perform the VFS_INOTIFY system call: inotify_init1(2),
 * inotify_add_watch(2) or inotify_rm_watch(2).
 */
  int fd = job_m_in.m_lc_vfs_inotify.fd;

  switch (job_m_in.m_lc_vfs_inotify.op) {
  case INOTIFY_INIT:
	return(in_init(job_m_in.m_lc_vfs_inotify.flags));
  case INOTIFY_ADD_WATCH:
	return(in_add_watch(fd, job_m_in.m_lc_vfs_inotify.name,
	    job_m_in.m_lc_vfs_inotify.len, job_m_in.m_lc_vfs_inotify.mask));
  case INOTIFY_RM_WATCH:
	return(in_rm_watch(fd, job_m_in.m_lc_vfs_inotify.wd));
  default:
	return(EINVAL);
  }
}

/*===========================================================================*
 *				inotify_read				     *
 *===========================================================================*/
int inotify_read(struct filp *f, int fd, vir_bytes buf, size_t size)
{
/* Copy whole events of inotify descriptor 'f' to the caller. Give the count
 * of bytes, or wait if there is no event.
 */
  struct inotify *in = f->filp_inotify;
  struct inotify_event *ev;
  size_t n, evlen;
  int r;

  (void) thread_exclusive();

  if (in->in_len == 0) {
	if (f->filp_flags & O_NONBLOCK)
		return(EAGAIN);
	fp->fp_inotify.fd = fd;
	fp->fp_inotify.buf = buf;
	fp->fp_inotify.nbytes = size;
	suspend(FP_BLOCKED_ON_INOTIFY);
	return(SUSPEND);
  }

  /* Whole events only; the first event must fit. */
  n = 0;
  while (n < in->in_len) {
	ev = (struct inotify_event *) &in->in_q[n];
	evlen = IN_EVSIZE + ev->len;
	if (n + evlen > size) break;
	n += evlen;
  }
  if (n == 0)
	return(EINVAL);

  if ((r = sys_datacopy_wrapper(SELF, (vir_bytes) in->in_q, who_e, buf,
      n)) != OK)
	return(r);

  memmove(in->in_q, &in->in_q[n], in->in_len - n);
  in->in_len -= n;
  in->in_last = (in->in_last != IN_LAST_NONE && in->in_last >= n) ?
      in->in_last - n : IN_LAST_NONE;
  if (in->in_overflow && in->in_len == 0)
	in->in_overflow = FALSE;
  return((int) n);
}

/*===========================================================================*
 *				inotify_nread				     *
 *===========================================================================*/
int inotify_nread(struct filp *f)
{
/* Give the bytes of events of inotify descriptor 'f' (FIONREAD). */

  return((int) f->filp_inotify->in_len);
}

/*===========================================================================*
 *				inotify_select				     *
 *===========================================================================*/
int inotify_select(struct filp *f, int ops)
{
/* Give the ready select operations of inotify descriptor 'f'. A descriptor
 * with events is readable. This function MUST NOT block its calling thread.
 */

  return((ops & SEL_RD) && f->filp_inotify->in_len > 0 ? SEL_RD : 0);
}

/*===========================================================================*
 *				inotify_close				     *
 *===========================================================================*/
void inotify_close(struct filp *f)
{
/* The last file descriptor of inotify descriptor 'f' closes. Remove its
 * watches, and let its readers continue: their read gives EBADF.
 */
  struct inotify *in = f->filp_inotify;
  struct in_watch *w;

  assert(in != NULL && in->in_in_use);
  (void) thread_exclusive();

  inotify_wake(in);
  in->in_in_use = FALSE;
  f->filp_inotify = NULL;
  free(in->in_q);
  in->in_q = NULL;

  for (w = &watches[0]; w < &watches[watch_top]; w++)
	if (w->w_in_use && w->w_in == in)
		watch_drop(w);
}

/*===========================================================================*
 *				init_inotify				     *
 *===========================================================================*/
void init_inotify(void)
{
/* Allocate the tables of inotify descriptors, watches and directory
 * entries.
 */

  nr_inotify = env_table_size(INOTIFY_PARAM, INOTIFY_DEFAULT, INOTIFY_MIN,
	INOTIFY_MAX, TRUE);
  nr_in_watches = env_table_size(IN_WATCHES_PARAM, IN_WATCHES_DEFAULT,
	IN_WATCHES_MIN, IN_WATCHES_MAX, TRUE);
  nr_in_parents = env_table_size(IN_PARENTS_PARAM, IN_PARENTS_DEFAULT,
	IN_PARENTS_MIN, IN_PARENTS_MAX, TRUE);
  inotifies = calloc(nr_inotify, sizeof(inotifies[0]));
  watches = calloc(nr_in_watches, sizeof(watches[0]));
  parents = calloc(nr_in_parents, sizeof(parents[0]));
  if (inotifies == NULL || watches == NULL || parents == NULL)
	panic("no memory for %d inotify descriptors and %d watches",
		nr_inotify, nr_in_watches);
}
