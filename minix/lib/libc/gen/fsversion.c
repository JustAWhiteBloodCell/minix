/* This procedure examines a file system and figures out whether it is
 * version 1 or version 2.  It returns the result as an int.  If the
 * file system is neither, it returns -1.  A typical call is:
 *
 *	n = fsversion("/dev/hd1", "df");
 *
 * The first argument is the special file for the file system.
 * The second is the program name, which is used in error messages.
 */

#include <sys/types.h>
#include <minix/config.h>
#include <minix/const.h>
#include <minix/minlib.h>
#include <minix/type.h>
#include <fcntl.h>
#include <unistd.h>
#include <stdio.h>
#include <string.h>

#include "mfs/const.h"

static char super[SUPER_BLOCK_BYTES];

#define MAGIC_OFFSET_MFS	0x18
#define MAGIC_OFFSET_EXT	0x38
#define MAGIC_OFFSET_ISO9660	0x8000
#define MAGIC_VALUE_EXT2	0xef53

/* The superblock of UFS (struct fs of FreeBSD) and its magic number. */
#define UFS1_SUPER		8192
#define UFS2_SUPER		65536
#define UFS_MAGIC_OFFSET	1372
#define UFS1_MAGIC		0x011954
#define UFS2_MAGIC		0x19540119

static int check_super(off_t offset, unsigned short magic)
{
	return (memcmp(super + offset, &magic, sizeof(magic)) == 0) ? 1 : 0;
}

/* Tell if the device has a UFS superblock with the magic number at 'offset'. */
static int check_ufs(int fd, off_t offset, u32_t magic)
{
	char sector[512];
	u32_t value;

	if (lseek(fd, offset + rounddown(UFS_MAGIC_OFFSET, sizeof(sector)),
	    SEEK_SET) == (off_t) -1 ||
	    read(fd, sector, sizeof(sector)) != sizeof(sector))
		return 0;
	memcpy(&value, &sector[UFS_MAGIC_OFFSET % sizeof(sector)],
	    sizeof(value));
	return value == magic;
}

int fsversion(char *dev, char *prog)
{
	int result = -1, fd;

	if ((fd = open(dev, O_RDONLY)) < 0) {
		std_err(prog);
		std_err(" cannot open ");
		perror(dev);
		return(-1);
	}

	/*
	 * First check UFS: newfs does not write to the place of the superblock
	 * of MFS and ext2, thus an old one can still be there. The programs that
	 * make those file systems write over the superblock of UFS.
	 */
	if (check_ufs(fd, UFS2_SUPER, UFS2_MAGIC) ||
	    check_ufs(fd, UFS1_SUPER, UFS1_MAGIC)) {
		result = FSVERSION_UFS;
		goto done;
	}

	lseek(fd, (off_t) SUPER_BLOCK_BYTES, SEEK_SET);	/* skip boot block */
	if (read(fd, (char *) &super, sizeof(super)) != sizeof(super)) {
		std_err(prog);
		std_err(" cannot read super block on ");
		perror(dev);
		close(fd);
		return(-1);
	}

	/* then check MFS, a valid MFS may look like EXT but not vice versa */
	if (check_super(MAGIC_OFFSET_MFS, SUPER_MAGIC)) {
		result = FSVERSION_MFS1;
		goto done;
	}
	else if (check_super(MAGIC_OFFSET_MFS, SUPER_V2)) {
		result = FSVERSION_MFS2;
		goto done;
	}
	else if (check_super(MAGIC_OFFSET_MFS, SUPER_V3)) {
		result = FSVERSION_MFS3;
		goto done;
	}

	/* check ext2 */
	if (check_super(MAGIC_OFFSET_EXT, MAGIC_VALUE_EXT2)) {
		result = FSVERSION_EXT2;
		goto done;
	}

	/* check ISO 9660 */
	lseek(fd, (off_t) MAGIC_OFFSET_ISO9660, SEEK_SET);
	if (read(fd, (char *) &super, sizeof(super)) == sizeof(super)) {
		if (memcmp(super+1, "CD001", 5) == 0) {
			result = FSVERSION_ISO9660;
			goto done;
		}
	}

done:
	close(fd);
	return result;
}
