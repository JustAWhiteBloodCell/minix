#ifndef __VFS_FPROC_H__
#define __VFS_FPROC_H__

#include "threads.h"

#include <sys/select.h>
#include <minix/safecopies.h>
#include <minix/sef.h>
#include <minix/bitmap.h>

/* This is the per-process information.  A slot is reserved for each potential
 * process. Thus NR_PROCS must be the same as in the kernel. It is not
 * possible or even necessary to tell when a slot is free here.
 */
#define LOCK_DEBUG 0
/* A file descriptor table. Each slot has one, but the threads of a process
 * use the table of the leader of the process.
 *
 * The table also keeps the working directory, the root directory and the
 * umask of the process, because they apply to all threads. A call that
 * changes them puts the new values here and increments 'fd_dirgen'. Each
 * slot of the process has its own copy in 'fp_wd', 'fp_rd' and 'fp_umask',
 * because a path lookup uses these fields while it blocks. A slot takes the
 * new values at the start of its next call (proc_dirs_sync()).
 */
/* The descriptors of a table are in chunks of FD_CHUNK descriptors. Chunk 0
 * of each table is static. VFS allocates the other chunks when a process
 * needs them (fdt_alloc()), and frees them when the slot is used again
 * (fdt_init_child()). A chunk does not move while it is allocated. Thus a
 * thread can read a descriptor of a table that another thread makes larger.
 */
#define FD_CHUNK	256		/* descriptors in a chunk */
#define FD_CHUNKS	(FD_TABLE_MAX / FD_CHUNK)

struct fdchunk {
  struct filp *fc_filp[FD_CHUNK];	/* the descriptors (free if NULL) */
  bitchunk_t fc_cloexec[BITMAP_CHUNKS(FD_CHUNK)]; /* FD_CLOEXEC */
};

EXTERN struct fdtable {
  struct fdchunk *fd_chunk[FD_CHUNKS];	/* NULL: all descriptors free */
  mutex_t fd_lock;		/* one VFS call at a time changes the table */
  struct vnode *fd_wd;		/* working directory; NULL if not set */
  struct vnode *fd_rd;		/* root directory; NULL if not set */
  mode_t fd_umask;		/* umask, as fp_umask */
  unsigned int fd_dirgen;	/* count of the changes of the three */
  int fd_nofile_cur;		/* RLIMIT_NOFILE: new descriptors are below */
  int fd_nofile_max;		/* the hard limit of fd_nofile_cur */
  int fd_nkqueues;		/* the kqueues of the table (event.c) */
} fdtable[NR_PROCS];

#define FDT_CHUNK(fdt, fd)	((fdt)->fd_chunk[(unsigned) (fd) / FD_CHUNK])

/* The filp of descriptor 'fd' (0 to FD_TABLE_MAX - 1) of table 'fdt'. NULL
 * if the descriptor is free.
 */
static inline struct filp *fdt_filp(struct fdtable *fdt, int fd)
{
  struct fdchunk *c = FDT_CHUNK(fdt, fd);

  return(c != NULL ? c->fc_filp[fd % FD_CHUNK] : NULL);
}

/* The entry of descriptor 'fd' of table 'fdt', to change it. The chunk of the
 * descriptor must be allocated: get_fd() and fdt_alloc() allocate it.
 */
#define FDT_FILP(fdt, fd)	(FDT_CHUNK(fdt, fd)->fc_filp[(fd) % FD_CHUNK])

/* FD_CLOEXEC of descriptor 'fd' of table 'fdt'. The descriptor must be open.
 */
#define FDT_CLOEXEC_SET(fdt, fd) \
	SET_BIT(FDT_CHUNK(fdt, fd)->fc_cloexec, (fd) % FD_CHUNK)
#define FDT_CLOEXEC_CLR(fdt, fd) \
	UNSET_BIT(FDT_CHUNK(fdt, fd)->fc_cloexec, (fd) % FD_CHUNK)
#define FDT_CLOEXEC_ISSET(fdt, fd) \
	(FDT_CHUNK(fdt, fd) != NULL && \
	 GET_BIT(FDT_CHUNK(fdt, fd)->fc_cloexec, (fd) % FD_CHUNK))

EXTERN struct fproc {
  unsigned fp_flags;

  pid_t fp_pid;			/* process id */
  endpoint_t fp_endpoint;	/* kernel endpoint number of this process */

  struct vnode *fp_wd;		/* working directory; NULL during reboot */
  struct vnode *fp_rd;		/* root directory; NULL during reboot */

  struct fdtable *fp_fdt;	/* the file descriptor table */
  unsigned int fp_dirgen;	/* fd_dirgen of the fp_wd, fp_rd, fp_umask */

  dev_t fp_tty;			/* major/minor of controlling tty */

  int fp_blocked_on;		/* what is it blocked on */
  unsigned int fp_sigcount;	/* count of the last VFS_PM_UNPAUSE from PM */
  union ixfer_fp_u {		/* state per blocking type */
	struct {			/* FP_BLOCKED_ON_PIPE */
		int callnr;		/* user call: VFS_READ or VFS_WRITE */
		int fd;			/* file descriptor for blocking call */
		vir_bytes buf;		/* user buffer address */
		size_t nbytes;		/* number of bytes left */
		size_t cum_io;		/* partial (write) result byte count */
	} u_pipe;
	struct {			/* FP_BLOCKED_ON_POPEN */
		int fd;			/* file descriptor for blocking call */
	} u_popen;
	struct {			/* FP_BLOCKED_ON_FLOCK */
		int fd;			/* file descriptor for blocking call */
		int cmd;		/* fcntl command, always F_SETLKW */
		vir_bytes arg;		/* user address of flock structure */
	} u_flock;
	/* nothing for FP_BLOCKED_ON_SELECT for now */
	struct {			/* FP_BLOCKED_ON_KEVENT */
		int fd;			/* the kqueue */
		vir_bytes eventlist;	/* user address of the events */
		size_t nevents;		/* space in 'eventlist' */
		int has_deadline;	/* 'deadline' applies */
		clock_t deadline;	/* uptime of the time-out */
	} u_kevent;
	struct {			/* FP_BLOCKED_ON_INOTIFY */
		int fd;			/* the inotify descriptor */
		vir_bytes buf;		/* user buffer address */
		size_t nbytes;		/* size of the buffer */
	} u_inotify;
	struct {			/* FP_BLOCKED_ON_CDEV */
		dev_t dev;		/* device number for blocking call */
		endpoint_t endpt;	/* driver endpoint */
		cp_grant_id_t grant;	/* data grant */
	} u_cdev;
	struct {			/* FP_BLOCKED_ON_SDEV */
		dev_t dev;		/* socket number for blocking call */
		int callnr;		/* user call: a VFS_ socket call */
		cp_grant_id_t grant[3];	/* data grant(s) */
		union ixfer_u_aux {
			int fd;		/* listener file descr. (VFS_ACCEPT) */
			vir_bytes buf;	/* user buffer address (VFS_RECVMSG) */
		} aux;			/* call-specific auxiliary data */
	} u_sdev;
  } fp_u;

  uid_t fp_realuid;		/* real user id */
  uid_t fp_effuid;		/* effective user id */
  gid_t fp_realgid;		/* real group id */
  gid_t fp_effgid;		/* effective group id */
  int fp_groupset;		/* the set of groups, in vfs_groupsets */
  mode_t fp_umask;		/* mask set by umask system call */

  mutex_t fp_lock;		/* mutex to lock fproc object */
  struct worker_thread *fp_worker;/* active worker thread, or NULL */
  void (*fp_func)(void);		/* handler function for pending work */
  message fp_msg;		/* pending or active message from process */
  message fp_pm_msg;		/* pending/active postponed PM request */
  message fp_sdev_reply;	/* socket driver reply, see FP_SDEV_REPLY */

  char fp_name[PROC_NAME_LEN];	/* Last exec() */
#if LOCK_DEBUG
  int fp_vp_rdlocks;		/* number of read-only locks on vnodes */
  int fp_vmnt_rdlocks;		/* number of read-only locks on vmnts */
#endif
} fproc[NR_PROCS];

/* A list of supplemental groups. The slots with the same list share one set,
 * and each slot has a reference to its set. Set 0 has no groups and no
 * reference count. Only the main thread gives references and makes sets (the
 * requests of PM); a worker thread can release a reference (an exit), thus
 * the reference count is atomic.
 */
#define VFS_GROUPSETS	512
struct vfs_groupset {
  int gs_refs;			/* slots that have this set */
  int gs_ngroups;		/* number of groups in gs_groups */
  gid_t gs_groups[NGROUPS_MAX];	/* the groups */
};
EXTERN struct vfs_groupset vfs_groupsets[VFS_GROUPSETS];
#define FP_NGROUPS(rfp)	(vfs_groupsets[(rfp)->fp_groupset].gs_ngroups)
#define FP_GROUPS(rfp)	(vfs_groupsets[(rfp)->fp_groupset].gs_groups)

/* Shortcuts for block state union substructures. */
#define fp_pipe		fp_u.u_pipe
#define fp_popen	fp_u.u_popen
#define fp_flock	fp_u.u_flock
#define fp_kevent	fp_u.u_kevent
#define fp_inotify	fp_u.u_inotify
#define fp_cdev		fp_u.u_cdev
#define fp_sdev		fp_u.u_sdev

/* fp_flags */
#define FP_NOFLAGS	 0000
#define FP_SRV_PROC	 0001	/* Set if process is a service */
#define FP_REVIVED	 0002	/* Indicates process is being revived */
#define FP_SESLDR	 0004	/* Set if process is session leader */
#define FP_PENDING	 0010	/* Set if process has pending work */
#define FP_EXITING	 0020	/* Set if process is exiting */
#define FP_PM_WORK	 0040	/* Set if process has a postponed PM request */
#define FP_THREAD	 0100	/* Set if slot is a thread, not a leader */
#define FP_KEVENT_RESUME 0200	/* kevent continues after a wake-up */
#define FP_SDEV_REPLY	 0400	/* fp_sdev_reply waits for the worker to end */
#define FP_PENDING_SRV	01000	/* The pending work may use each worker */
#define FP_REBOOT	02000	/* A reboot closed the files of the process */

/* Field values. */
#define NOT_REVIVING       0xC0FFEEE	/* process is not being revived */
#define REVIVING           0xDEEAD	/* process is being revived from suspension */
#define PID_FREE	   0	/* process slot free */

/*
 * Upon request from the MIB service, this table is filled with a relatively
 * small subset of per-process fields, so that the MIB service can avoid
 * pulling in the entire fproc table.  Other fields may be added to this
 * structure as required by the MIB service.
 */
EXTERN struct fproc_light {
  dev_t fpl_tty;		/* copy of fproc.fp_tty */
  int fpl_blocked_on;		/* copy of fproc.fp_blocked_on */
  endpoint_t fpl_task;		/* copy of fproc.fp_task */
} fproc_light[NR_PROCS];

#endif /* __VFS_FPROC_H__ */
