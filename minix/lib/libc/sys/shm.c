/* POSIX shared memory objects and memfd_create(2).
 *
 * Shared memory objects are files in SHMFS, which is mounted on /dev/shm.
 * Each file of SHMFS is a memory object of VM: mmap(2) maps its pages
 * directly, also as a writable shared mapping.
 */

#include <sys/cdefs.h>
#include "namespace.h"

#include <sys/mman.h>
#include <sys/stat.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#ifdef __weak_alias
__weak_alias(shm_open, _shm_open)
__weak_alias(shm_unlink, _shm_unlink)
#endif

#define SHM_DIR		"/dev/shm/"

/* Make the path in SHMFS of the shared memory object 'name'. The name must
 * start with a slash, and must not have other slashes.
 */
static int shm_path(const char *name, char *path, size_t size)
{
	if(name[0] != '/' || name[1] == '\0' || strchr(name + 1, '/') != NULL) {
		errno = EINVAL;
		return -1;
	}
	if(strlen(name + 1) > NAME_MAX ||
	    snprintf(path, size, "%s%s", SHM_DIR, name + 1) >= (int) size) {
		errno = ENAMETOOLONG;
		return -1;
	}
	return 0;
}

int shm_open(const char *name, int oflag, mode_t mode)
{
	char path[PATH_MAX];

	if(shm_path(name, path, sizeof(path)) != 0)
		return -1;
	if(oflag & ~(O_ACCMODE | O_CREAT | O_EXCL | O_TRUNC | O_CLOEXEC)) {
		errno = EINVAL;
		return -1;
	}
	return open(path, oflag | O_NOFOLLOW, mode);
}

int shm_unlink(const char *name)
{
	char path[PATH_MAX];

	if(shm_path(name, path, sizeof(path)) != 0)
		return -1;
	return unlink(path);
}

/* Make an anonymous memory file: a file of SHMFS that has no name. The
 * name argument is only for diagnostics. File seals are not supported:
 * MFD_ALLOW_SEALING is accepted, and F_ADD_SEALS is not available.
 */
int memfd_create(const char *name, unsigned int flags)
{
	static unsigned int counter;
	char path[PATH_MAX];
	int fd, tries, saved;

	if(name == NULL || strlen(name) > NAME_MAX - 32 ||
	    (flags & ~(MFD_CLOEXEC | MFD_ALLOW_SEALING))) {
		errno = EINVAL;
		return -1;
	}

	for(tries = 0; tries < 100; tries++) {
		snprintf(path, sizeof(path), "%s.memfd.%d.%u.%s", SHM_DIR,
		    getpid(), counter++, name);
		fd = open(path, O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW |
		    ((flags & MFD_CLOEXEC) ? O_CLOEXEC : 0), 0600);
		if(fd >= 0) {
			saved = errno;
			(void) unlink(path);
			if((flags & MFD_ALLOW_SEALING) &&
			    fcntl(fd, F_ALLOW_SEALING) != 0) {
				saved = errno;
				(void) close(fd);
				errno = saved;
				return -1;
			}
			errno = saved;
			return fd;
		}
		if(errno != EEXIST)
			return -1;
	}
	return -1;
}
