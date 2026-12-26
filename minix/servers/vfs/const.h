#ifndef __VFS_CONST_H__
#define __VFS_CONST_H__

/* Tables sizes */
#define NR_SRV_WTHREADS	   8	/* # worker threads only for services */
#define NR_WTHREADS	  (8 + NR_SRV_WTHREADS) /* # slots in worker thread table */
#define NR_GRANTS	 256	/* # memory grants at the start */
#define NR_SOCKDEVS	   8	/* # slots in smap table */

#define NR_NONEDEVS	FS_MAX_MOUNTS	/* # slots in nonedev bitmap */

/* The sizes of the tables that VFS allocates at the start (env_table_size()). A
 * boot parameter can change each size, between its minimum and its maximum.
 */
#define FILPS_PARAM	"vfs_files"	/* filps: open files of all processes */
#define FILPS_DEFAULT	32768
#define FILPS_MIN	1024
#define FILPS_MAX	(1 << 20)
#define VNODES_PARAM	"vfs_vnodes"	/* vnodes: files in use and cached */
#define VNODES_DEFAULT	32768
#define VNODES_MIN	1024
#define VNODES_MAX	(1 << 20)
#define LOCKS_PARAM	"vfs_locks"	/* fcntl(2) locks of all files */
#define LOCKS_DEFAULT	16384
#define LOCKS_MIN	64
#define LOCKS_MAX	(1 << 20)
#define MNTS_PARAM	"vfs_mounts"	/* mounts (vmnt) */
#define MNTS_DEFAULT	1024
#define MNTS_MIN	64
#define MNTS_MAX	FS_MAX_MOUNTS
#define KQUEUES_PARAM	"vfs_kqueues"	/* kqueues of all processes */
#define KQUEUES_DEFAULT	512
#define KQUEUES_MIN	16
#define KQUEUES_MAX	16384
#define KNOTES_PARAM	"vfs_knotes"	/* events in all kqueues */
#define KNOTES_DEFAULT	16384
#define KNOTES_MIN	256
#define KNOTES_MAX	(1 << 20)
#define INOTIFY_PARAM	"vfs_inotify"	/* inotify descriptors */
#define INOTIFY_DEFAULT	512
#define INOTIFY_MIN	16
#define INOTIFY_MAX	16384
#define IN_WATCHES_PARAM "vfs_in_watches" /* watches of all inotify descriptors */
#define IN_WATCHES_DEFAULT 65536
#define IN_WATCHES_MIN	1024
#define IN_WATCHES_MAX	(1 << 20)
#define IN_PARENTS_PARAM "vfs_in_parents" /* open files in watched directories */
#define IN_PARENTS_DEFAULT 4096
#define IN_PARENTS_MIN	256
#define IN_PARENTS_MAX	(1 << 20)

/* RLIMIT_NOFILE: the descriptors of a process. The boot parameters
 * vfs_nofile and vfs_nofile_max set the soft limit and the hard limit of
 * init. FD_TABLE_MAX is the largest table; VM, which keeps one descriptor
 * for each file that a process maps (fdref.c of VM), has a table of that size.
 */
#define FD_TABLE_MAX	65536
#define NOFILE_PARAM	"vfs_nofile"
#define NOFILE_DEFAULT	OPEN_MAX
#define NOFILE_MAX_PARAM "vfs_nofile_max"
#define NOFILE_MAX_DEFAULT FD_TABLE_MAX

/* Miscellaneous constants */
#define SU_UID 	 ((uid_t) 0)	/* super_user's uid_t */
#define SYS_UID  ((uid_t) 0)	/* uid_t for system processes and INIT */
#define SYS_GID  ((gid_t) 0)	/* gid_t for system processes and INIT */

#define FP_BLOCKED_ON_NONE	0 /* not blocked */
#define FP_BLOCKED_ON_PIPE	1 /* susp'd on pipe */
#define FP_BLOCKED_ON_FLOCK	2 /* susp'd on file lock */
#define FP_BLOCKED_ON_POPEN	3 /* susp'd on pipe open */
#define FP_BLOCKED_ON_SELECT	4 /* susp'd on select */
#define FP_BLOCKED_ON_CDEV	5 /* blocked on character device I/O */
#define FP_BLOCKED_ON_SDEV	6 /* blocked on socket I/O */
#define FP_BLOCKED_ON_KEVENT	7 /* susp'd on kevent */
#define FP_BLOCKED_ON_INOTIFY	8 /* susp'd on read of inotify */

/* test if the process is blocked on something */
#define fp_is_blocked(fp)	((fp)->fp_blocked_on != FP_BLOCKED_ON_NONE)

#define INVALID_THREAD	((thread_t) -1) 	/* known-invalid thread ID */

#define SYMLOOP		16

#define LABEL_MAX	16	/* maximum label size (including '\0'). Should
				 * not be smaller than 16 or bigger than
				 * M_PATH_STRING_MAX.
				 */
#define FSTYPE_MAX	VFS_NAMELEN	/* maximum file system type size */

/* possible select() operation types; read, write, errors */
#define SEL_RD		CDEV_OP_RD
#define SEL_WR		CDEV_OP_WR
#define SEL_ERR		CDEV_OP_ERR
#define SEL_NOTIFY	CDEV_NOTIFY /* not a real select operation */
#define SEL_EMPTY	SDEV_OP_EMPTY /* sockets: the send buffer is empty */
#define SEL_RDHUP	SDEV_OP_RDHUP /* sockets: the end of receive (kqueue) */
#define SEL_WRHUP	SDEV_OP_WRHUP /* sockets: the end of send (kqueue) */
#define SEL_HUP		SDEV_OP_HUP /* poll(2): hang-up of a pipe or a socket */
#define SEL_SOCK_HUPS	(SEL_RDHUP | SEL_WRHUP) /* for sockets only */
#define SEL_ALL		(SEL_RD | SEL_WR | SEL_ERR | SEL_EMPTY | SEL_RDHUP | \
			 SEL_WRHUP | SEL_HUP)
/* If these constants diverge, VFS must be extended to perform mapping. */
#if (CDEV_OP_RD != SDEV_OP_RD || CDEV_OP_WR != SDEV_OP_WR || \
    CDEV_OP_ERR != SDEV_OP_ERR || CDEV_NOTIFY != SDEV_NOTIFY)
#error "CDEV and SDEV select constants are different"
#endif

/* special driver endpoint for CTTY_MAJOR; must be able to pass isokendpt() */
#define CTTY_ENDPT	VFS_PROC_NR

#endif
