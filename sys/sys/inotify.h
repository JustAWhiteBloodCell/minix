/*	MINIX-CS inotify(7)	*/

/*
 * inotify of MINIX-CS. VFS keeps the inotify descriptors and the watches
 * (minix/servers/vfs/inotify.c). The events and the flags have the values
 * of Linux and FreeBSD; the record that read(2) gives is struct
 * inotify_event, with the name of the entry after it. The name has a NUL
 * at its end, and NUL bytes after it to the next multiple of 4 bytes; 'len'
 * includes these bytes.
 */

#ifndef _SYS_INOTIFY_H_
#define _SYS_INOTIFY_H_

#include <sys/cdefs.h>
#include <sys/featuretest.h>
#include <machine/int_types.h>

/* Flags for inotify_init1(): O_NONBLOCK and O_CLOEXEC. */
#define	IN_NONBLOCK	0x00000004
#define	IN_CLOEXEC	0x00400000

struct inotify_event {
	int		wd;	/* the watch, or -1 for IN_Q_OVERFLOW */
	__uint32_t	mask;	/* the event and the IN_ISDIR flag */
	__uint32_t	cookie;	/* the same for the two events of a rename */
	__uint32_t	len;	/* the bytes of 'name' */
	char		name[];	/* the entry of a watched directory */
};

/* Events, in the mask of a watch and of an event. */
#define	IN_ACCESS		0x00000001	/* read */
#define	IN_MODIFY		0x00000002	/* write or truncate */
#define	IN_ATTRIB		0x00000004	/* mode, owner, times, links */
#define	IN_CLOSE_WRITE		0x00000008	/* close of a file open for writing */
#define	IN_CLOSE_NOWRITE	0x00000010	/* other close */
#define	IN_CLOSE		(IN_CLOSE_WRITE | IN_CLOSE_NOWRITE)
#define	IN_OPEN			0x00000020	/* open */
#define	IN_MOVED_FROM		0x00000040	/* rename: the old entry */
#define	IN_MOVED_TO		0x00000080	/* rename: the new entry */
#define	IN_MOVE			(IN_MOVED_FROM | IN_MOVED_TO)
#define	IN_CREATE		0x00000100	/* new entry */
#define	IN_DELETE		0x00000200	/* removed entry */
#define	IN_DELETE_SELF		0x00000400	/* the watched file is removed */
#define	IN_MOVE_SELF		0x00000800	/* the watched file is renamed */
#define	IN_ALL_EVENTS		0x00000fff

/* Flags of inotify_add_watch(). */
#define	IN_ONLYDIR		0x01000000	/* the path must be a directory */
#define	IN_DONT_FOLLOW		0x02000000	/* do not follow a last symlink */
#define	IN_EXCL_UNLINK		0x04000000	/* accepted, no effect */
#define	IN_MASK_CREATE		0x10000000	/* fail if a watch exists */
#define	IN_MASK_ADD		0x20000000	/* add to the mask of a watch */
#define	IN_ONESHOT		0x80000000	/* remove after the first event */

/* Flags in the mask of an event only. */
#define	IN_UNMOUNT		0x00002000	/* the file system is unmounted */
#define	IN_Q_OVERFLOW		0x00004000	/* events were lost */
#define	IN_IGNORED		0x00008000	/* the watch is removed */
#define	IN_ISDIR		0x40000000	/* the file is a directory */

__BEGIN_DECLS
int	inotify_init(void);
int	inotify_init1(int);
int	inotify_add_watch(int, const char *, __uint32_t);
int	inotify_add_watch_at(int, int, const char *, __uint32_t);
int	inotify_rm_watch(int, int);
__END_DECLS

#endif /* !_SYS_INOTIFY_H_ */
