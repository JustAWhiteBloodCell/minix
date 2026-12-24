/*
 * Check the seals of memfd files (fcntl(2) F_ADD_SEALS and F_GET_SEALS,
 * as in FreeBSD and Linux).
 *
 * Root cause: <fcntl.h> did not define F_ADD_SEALS, F_GET_SEALS and the
 * F_SEAL_* bits, and VFS had no seals. memfd_create(2) accepted
 * MFD_ALLOW_SEALING but ignored it. The X server (Xext/shm.c) seals its
 * memfd files with F_SEAL_SHRINK, so that a client cannot make the file
 * smaller under the server, and does not compile without the names.
 *
 * The check: a memfd file without MFD_ALLOW_SEALING has F_SEAL_SEAL and
 * takes no seals; with MFD_ALLOW_SEALING, F_SEAL_SHRINK stops ftruncate()
 * to a smaller size, F_SEAL_GROW stops ftruncate() to a larger
 * size and a write after the end, and F_SEAL_SEAL stops new seals. Seals
 * that limit writes are not supported (EINVAL).
 */

#include <sys/mman.h>
#include <sys/stat.h>

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static int failures;

static void
fail(const char *what)
{
	printf("FAIL: %s (errno %d)\n", what, errno);
	failures++;
}

static off_t
size_of(int fd)
{
	struct stat st;

	if (fstat(fd, &st) != 0)
		return -1;
	return st.st_size;
}

int
main(void)
{
	char buf[64];
	int fd, seals;

	alarm(30);

	/* Without MFD_ALLOW_SEALING. */
	if ((fd = memfd_create("seals", MFD_CLOEXEC)) < 0) {
		perror("memfd_create");
		return 2;
	}
	if ((seals = fcntl(fd, F_GET_SEALS)) != F_SEAL_SEAL)
		fail("memfd without MFD_ALLOW_SEALING: F_GET_SEALS is not "
		    "F_SEAL_SEAL");
	if (fcntl(fd, F_ADD_SEALS, F_SEAL_SHRINK) != -1 || errno != EPERM)
		fail("memfd without MFD_ALLOW_SEALING: F_ADD_SEALS does not "
		    "give EPERM");
	close(fd);

	/* With MFD_ALLOW_SEALING. */
	if ((fd = memfd_create("seals", MFD_CLOEXEC | MFD_ALLOW_SEALING)) < 0) {
		perror("memfd_create MFD_ALLOW_SEALING");
		return 2;
	}
	if ((seals = fcntl(fd, F_GET_SEALS)) != 0)
		fail("memfd with MFD_ALLOW_SEALING: F_GET_SEALS is not 0");
	if (ftruncate(fd, 4096) != 0)
		fail("ftruncate to 4096");
	if (fcntl(fd, F_ADD_SEALS, F_SEAL_WRITE) != -1 || errno != EINVAL)
		fail("F_SEAL_WRITE does not give EINVAL");

	if (fcntl(fd, F_ADD_SEALS, F_SEAL_SHRINK) != 0)
		fail("F_ADD_SEALS F_SEAL_SHRINK");
	if (fcntl(fd, F_GET_SEALS) != F_SEAL_SHRINK)
		fail("F_GET_SEALS is not F_SEAL_SHRINK");
	if (ftruncate(fd, 1024) != -1 || errno != EPERM)
		fail("F_SEAL_SHRINK: ftruncate to a smaller size does not give "
		    "EPERM");
	if (size_of(fd) != 4096)
		fail("F_SEAL_SHRINK: the size changed");
	if (ftruncate(fd, 8192) != 0)
		fail("F_SEAL_SHRINK: ftruncate to a larger size fails");

	if (fcntl(fd, F_ADD_SEALS, F_SEAL_GROW | F_SEAL_SEAL) != 0)
		fail("F_ADD_SEALS F_SEAL_GROW | F_SEAL_SEAL");
	if (ftruncate(fd, 16384) != -1 || errno != EPERM)
		fail("F_SEAL_GROW: ftruncate to a larger size does not give "
		    "EPERM");
	memset(buf, 'x', sizeof(buf));
	if (pwrite(fd, buf, sizeof(buf), 8192 - 16) != -1 || errno != EPERM)
		fail("F_SEAL_GROW: a write after the end does not give EPERM");
	if (pwrite(fd, buf, sizeof(buf), 100) != (ssize_t)sizeof(buf))
		fail("F_SEAL_GROW: a write in the file fails");
	if (size_of(fd) != 8192)
		fail("F_SEAL_GROW: the size changed");
	if (fcntl(fd, F_ADD_SEALS, F_SEAL_SHRINK) != -1 || errno != EPERM)
		fail("F_SEAL_SEAL: F_ADD_SEALS does not give EPERM");
	if (fcntl(fd, F_GET_SEALS) !=
	    (F_SEAL_SEAL | F_SEAL_SHRINK | F_SEAL_GROW))
		fail("F_GET_SEALS does not give the three seals");
	close(fd);

	/* A regular file does not take seals. */
	fd = open("/tmp/memfd_seals.tmp", O_RDWR | O_CREAT | O_TRUNC, 0600);
	if (fd < 0) {
		perror("open");
		return 2;
	}
	unlink("/tmp/memfd_seals.tmp");
	if (fcntl(fd, F_ADD_SEALS, F_SEAL_SHRINK) != -1 || errno != EPERM)
		fail("a regular file: F_ADD_SEALS does not give EPERM");
	if (fcntl(fd, F_ALLOW_SEALING) != -1 || errno != EPERM)
		fail("a regular file: F_ALLOW_SEALING does not give EPERM");
	close(fd);

	if (failures == 0)
		printf("memfd_seals: all checks pass\n");
	return failures == 0 ? 0 : 1;
}
