/*
 * Functions of FreeBSD libraries that the UFS utilities use (see
 * ../../include/fbsd_compat.h).
 */
#include <sys/param.h>
#include <sys/stat.h>
#include <sys/uio.h>

#include <paths.h>
#include <stdio.h>
#include <string.h>

#include <mntopts.h>

/* The status of the block device 'name', also without "/dev/". */
static int
stat_device(const char *name, struct stat *st)
{
	char path[MAXPATHLEN];

	if (stat(name, st) == 0)
		return (0);
	if (name[0] == '/')
		return (-1);
	snprintf(path, sizeof(path), "%s%s", _PATH_DEV, name);
	return (stat(path, st));
}

struct statfs *
getmntpoint(const char *name)
{
	struct stat st, mntst;
	struct statfs *mnt;
	int i, n;

	if (stat_device(name, &st) != 0)
		return (NULL);
	n = getmntinfo(&mnt, MNT_NOWAIT);
	for (i = 0; i < n; i++) {
		if (S_ISBLK(st.st_mode)) {
			if (stat_device(mnt[i].f_mntfromname, &mntst) == 0 &&
			    S_ISBLK(mntst.st_mode) &&
			    mntst.st_rdev == st.st_rdev)
				return (&mnt[i]);
		} else if (strcmp(name, mnt[i].f_mntonname) == 0)
			return (&mnt[i]);
	}
	return (NULL);
}

int
chkdoreload(struct statfs *mnt,
    void (*prtmsg)(const char *, ...) __printflike(1, 2))
{

	/* A utility cannot change a file system that is mounted for
	 * writing. */
	if (mnt == NULL || (mnt->f_flags & MNT_RDONLY) == 0)
		return (0);
	if (prtmsg != NULL)
		prtmsg("mount %s again to use the changes\n",
		    mnt->f_mntonname);
	return (1);
}

/* Only the background check of fsck_ffs uses this function and nmount(). */
void
build_iovec(struct iovec **iov __unused, int *iovlen __unused,
    const char *name __unused, void *val __unused, size_t len __unused)
{
}

int
nmount(struct iovec *iov __unused, unsigned int niov __unused,
    int flags __unused)
{

	errno = EOPNOTSUPP;
	return (-1);
}

void *
reallocarray(void *ptr, size_t n, size_t size)
{

	if (size != 0 && n > SIZE_MAX / size) {
		errno = ENOMEM;
		return (NULL);
	}
	return (realloc(ptr, n * size));
}
