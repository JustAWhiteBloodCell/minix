#ifndef __VFS_LOCK_H__
#define __VFS_LOCK_H__

/* The fcntl(2) locks. Each vnode has a list of the locks of its file
 * (v_locks). The free entries are in a free list. VFS allocates all entries at
 * the start (init_locks()).
 */
struct file_lock {
  short lock_type;		/* F_RDLOCK or F_WRLOCK; 0 means unused slot */
  pid_t lock_pid;		/* pid of the process holding the lock */
  struct vnode *lock_vnode;
  off_t lock_first;		/* offset of first byte locked */
  off_t lock_last;		/* offset of last byte locked */
  struct file_lock *lock_next;	/* next lock of the vnode, or next free lock */
};

#endif
