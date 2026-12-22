/*
 * Checks mount(2) with MS_SOURCE: the source of the mount is a name for the
 * file server and not a block device, as a dataset of ZFS ("tank/home"). Run
 * it with mount_source.sh, which starts the file server mount_source_fs.
 *
 * Root cause: VFS looked up each source as a path and gave ENOENT or ENOTBLK
 * if it was not a block device, and REQ_READSUPER had no name for the server.
 */
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static int failures;

#define FAIL(...) do {							\
	printf("FAIL: " __VA_ARGS__);					\
	printf("\n");							\
	failures++;							\
} while (0)

/* The checksum of mount_source_fs.c. */
static off_t
checksum(const char *s)
{
	off_t sum = 0;

	while (*s != '\0')
		sum = sum * 31 % 1000003 + (unsigned char)*s++;
	return sum;
}

static void
check_mount(char *source, char *type, char *dir)
{
	struct statvfs sv;
	struct stat st;

	if (minix_mount(source, dir, 0, MS_EXISTING | MS_SOURCE, type,
	    NULL) != 0) {
		FAIL("mount %s: %s", source, strerror(errno));
		return;
	}
	if (stat(dir, &st) != 0)
		FAIL("stat, source %s: %s", source, strerror(errno));
	else if (st.st_size != checksum(source))
		FAIL("the server got a different name than %s", source);
	if (statvfs(dir, &sv) != 0)
		FAIL("statvfs, source %s: %s", source, strerror(errno));
	else if (strcmp(sv.f_mntfromname, source) != 0)
		FAIL("the mount table has %s, not %s", sv.f_mntfromname,
		    source);
	/* Without MS_EXISTING: the server must keep running also then. */
	if (minix_umount(dir, 0) != 0)
		FAIL("umount, source %s: %s", source, strerror(errno));
}

static void
check_error(char *source, int srvflags, char *type, char *dir, int error)
{

	if (minix_mount(source, dir, 0, MS_EXISTING | srvflags, type,
	    NULL) == 0) {
		FAIL("mount %s, flags %x: no error", source ? source : "NULL",
		    srvflags);
		(void)minix_umount(dir, MS_EXISTING);
	} else if (errno != error)
		FAIL("mount %s, flags %x: error %d, not %d",
		    source ? source : "NULL", srvflags, errno, error);
}

/* mount_source TYPE DIR OTHER: OTHER is a server that uses no names. */
int
main(int argc, char *argv[])
{
	char *type, *dir;

	if (argc != 4)
		return 2;
	type = argv[1];
	dir = argv[2];

	check_mount("tank/home", type, dir);
	/* The next mount gets its own name, also one that is a real path. */
	check_mount("/etc/passwd", type, dir);
	check_mount("a name with spaces@snap", type, dir);

	check_error("refuse", MS_SOURCE, type, dir, ENXIO);
	check_error("tank/home", 0, type, dir, ENOENT);
	check_error("/etc/passwd", 0, type, dir, ENOTBLK);
	check_error(NULL, MS_SOURCE, type, dir, EINVAL);
	check_error("", MS_SOURCE, type, dir, EINVAL);
	check_error("tank/home", MS_SOURCE, argv[3], dir, ENOTBLK);

	/* The errors keep the server and the directory usable. */
	check_mount("tank/home", type, dir);
	return failures != 0;
}
