/*
 * libfbsdvfs: a file system of FreeBSD as a file server of MINIX-CS. See
 * docs/ufs.md.
 */
#ifndef _FBSDVFS_H_
#define _FBSDVFS_H_

/*
 * Run the file server for the file system type 'fstype' of FreeBSD (the name
 * of its VFS_SET()). Call it from main() after sef_startup(). It returns when
 * the file system is unmounted and the service must end.
 */
void	fbsdvfs_service(const char *fstype);
/*
 * As fbsdvfs_service(), for a file system without one disk of its own. The
 * source of a mount is a name (MS_SOURCE of mount(2)), which the file system
 * gets as "from". The process also serves its character devices
 * (make_dev(9)). The function returns at the signal SIGTERM.
 */
void	fbsdvfs_service_named(const char *fstype);
/*
 * Ask VM for its low-memory notification (vm_lowmem_notify()): the server
 * then runs the handlers of the event vm_lowmem, which make the caches
 * smaller. Call it before fbsdvfs_service(). The configuration of the service
 * must allow the VM call LOWMEM.
 */
void	fbsdvfs_lowmem_notify(void);
/* The SEF signal handler of the server. */
void	fbsdvfs_signal(int signo);

#endif /* !_FBSDVFS_H_ */
