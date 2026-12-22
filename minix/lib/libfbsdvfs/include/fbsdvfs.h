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
/* The SEF signal handler of the server. */
void	fbsdvfs_signal(int signo);

#endif /* !_FBSDVFS_H_ */
