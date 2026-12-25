/*
 * rootprobe: find the disk of the root file system by the disk signature in
 * its master boot record (MBR), and tell what the disks hold.
 *
 * The boot RAM disk (minix/drivers/storage/ramdisk/rc) uses this program.
 * A disk image or an installed disk gives the signature of its MBR in the
 * boot option rootdisksig. The RAM disk then mounts the root file system
 * from the disk with that signature, not from the first disk of the first
 * controller: on a computer with an internal disk, a system on a USB stick
 * must not take the internal disk.
 *
 * rootprobe [-t seconds] -s signature disk ...
 *	Print the first disk whose MBR has the signature (hexadecimal). A
 *	disk that cannot be read is not the root disk. With -t, try again
 *	each second until the time is over: a USB disk comes after its
 *	driver starts.
 * rootprobe -g disk
 *	Print the signature of the disk. minix-install(8) gives it to the boot
 *	option rootdisksig.
 * rootprobe -r device
 *	If the device has a file system that can be the root file system,
 *	print its type for mount(8) and fsck(8) (mfs, ufs or zfs) and exit
 *	with 0. If not, tell what the device has.
 * rootprobe -z device
 *	Print the name of the ZFS pool on the device.
 * rootprobe -l disk ...
 *	For each disk that can be read, show its signature and, for each
 *	partition, its type, its size and the file system on it.
 */

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define SECTOR		512
#define MBR_SIG_OFF	440	/* the disk signature (4 bytes) */
#define MBR_TABLE_OFF	446	/* the 4 partition entries */
#define MBR_ENTRY	16
#define MBR_MAGIC_OFF	510	/* 0x55 0xAA */
#define NR_PARTS	4

#define SUPER_OFF	1024	/* the superblock of MINIX 3 and ext2 */
#define MFS_MAGIC_OFF	24
#define MFS_MAGIC_V3	0x4d5a
#define EXT2_MAGIC_OFF	56
#define EXT2_MAGIC	0xef53
#define UFS1_SUPER	8192
#define UFS2_SUPER	65536
#define UFS_MAGIC_OFF	1372
#define UFS1_MAGIC	0x011954
#define UFS2_MAGIC	0x19540119
#define HEAD_SIZE	(UFS1_SUPER + 2048)
/*
 * ZFS: the first vdev label is at the start of the device. Its nvlist, in XDR
 * (big-endian), starts at 16 KB. Each pair has its encoded size, its decoded
 * size, the name, the data type, the number of elements and the value.
 */
#define ZFS_NVLIST	16384
#define ZFS_NVSIZE	(112 * 1024)
#define DATA_TYPE_STRING 9
#define POOL_NAME_MAX	256

static const char *progname = "rootprobe";

static uint16_t
le16(const unsigned char *p)
{
	return p[0] | (p[1] << 8);
}

static uint32_t
le32(const unsigned char *p)
{
	return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint32_t
be32(const unsigned char *p)
{
	return ((uint32_t)p[0] << 24) | (p[1] << 16) | (p[2] << 8) | p[3];
}

/*
 * Read len bytes at offset off of a device. Return 0, or -1 if the device
 * cannot be read.
 */
static int
read_at(const char *dev, off_t off, unsigned char *buf, size_t len)
{
	ssize_t r;
	int fd;

	if ((fd = open(dev, O_RDONLY)) < 0)
		return -1;
	r = pread(fd, buf, len, off);
	close(fd);
	return r == (ssize_t)len ? 0 : -1;
}

/*
 * Read the MBR of a disk. Return 0, or -1 if the disk cannot be read or has
 * no MBR.
 */
static int
read_mbr(const char *disk, unsigned char mbr[SECTOR])
{
	if (read_at(disk, 0, mbr, SECTOR) != 0)
		return -1;
	if (mbr[MBR_MAGIC_OFF] != 0x55 || mbr[MBR_MAGIC_OFF + 1] != 0xaa)
		return -1;
	return 0;
}

/*
 * Copy the pool name of the ZFS label of a device to name. Return 0, or -1 if
 * the device has no ZFS label.
 */
static int
zfs_pool(const char *dev, char name[POOL_NAME_MAX])
{
	static unsigned char nv[ZFS_NVSIZE];
	const unsigned char *p, *pair, *end = nv + ZFS_NVSIZE;
	uint32_t esize, nlen, vlen;

	/* The header: XDR encoding (1); then the version and the flags. */
	if (read_at(dev, ZFS_NVLIST, nv, sizeof(nv)) != 0 || nv[0] != 1 ||
	    be32(nv + 4) != 0)
		return -1;
	for (pair = nv + 12; pair + 16 <= end; pair += esize) {
		esize = be32(pair);
		if (esize < 16 || esize > (size_t)(end - pair))
			break;
		nlen = be32(pair + 8);
		if (nlen > esize - 16)
			break;
		p = pair + 12 + ((nlen + 3) & ~3U);
		if (p + 12 > pair + esize)
			break;
		if (be32(p) != DATA_TYPE_STRING || nlen != 4 ||
		    memcmp(pair + 12, "name", 4) != 0)
			continue;
		vlen = be32(p + 8);
		if (vlen == 0 || vlen >= POOL_NAME_MAX ||
		    vlen > (size_t)(pair + esize - p - 12))
			break;
		memcpy(name, p + 12, vlen);
		name[vlen] = '\0';
		return 0;
	}
	return -1;
}

/*
 * Return the name of the file system on a device, or NULL if the device
 * cannot be read.
 */
static const char *
fs_name(const char *dev)
{
	static unsigned char head[HEAD_SIZE];
	unsigned char ufs2[2048];
	char pool[POOL_NAME_MAX];

	if (read_at(dev, 0, head, sizeof(head)) != 0)
		return NULL;
	if (le16(head + SUPER_OFF + MFS_MAGIC_OFF) == MFS_MAGIC_V3)
		return "MINIX 3";
	if (le16(head + SUPER_OFF + EXT2_MAGIC_OFF) == EXT2_MAGIC)
		return "ext2/ext3/ext4";
	if (memcmp(head + 3, "NTFS    ", 8) == 0)
		return "NTFS";
	if (memcmp(head + 3, "EXFAT   ", 8) == 0)
		return "exFAT";
	if (memcmp(head + 82, "FAT32   ", 8) == 0 ||
	    memcmp(head + 54, "FAT1", 4) == 0)
		return "FAT";
	if (le32(head + UFS1_SUPER + UFS_MAGIC_OFF) == UFS1_MAGIC)
		return "UFS1";
	if (read_at(dev, UFS2_SUPER, ufs2, sizeof(ufs2)) == 0 &&
	    le32(ufs2 + UFS_MAGIC_OFF) == UFS2_MAGIC)
		return "UFS2";
	if (zfs_pool(dev, pool) == 0)
		return "ZFS";
	return "unknown";
}

/*
 * Find the first disk whose MBR has the signature. Return its index in
 * disks, or -1.
 */
static int
find_disk(uint32_t sig, char **disks, int nr_disks)
{
	unsigned char mbr[SECTOR];
	int i;

	for (i = 0; i < nr_disks; i++)
		if (read_mbr(disks[i], mbr) == 0 &&
		    le32(mbr + MBR_SIG_OFF) == sig)
			return i;
	return -1;
}

static void
list_disk(const char *disk)
{
	unsigned char mbr[SECTOR];
	const unsigned char *e;
	char part[64];
	const char *fs;
	int i;

	if (read_mbr(disk, mbr) != 0) {
		if ((fs = fs_name(disk)) != NULL)
			printf("  %s: no MBR, file system: %s\n", disk, fs);
		return;
	}
	printf("  %s: disk signature %08x\n", disk,
	    (unsigned)le32(mbr + MBR_SIG_OFF));
	for (i = 0; i < NR_PARTS; i++) {
		e = mbr + MBR_TABLE_OFF + i * MBR_ENTRY;
		if (e[4] == 0)
			continue;
		snprintf(part, sizeof(part), "%sp%d", disk, i);
		if (e[4] == 0xee)
			fs = "GPT disk";
		else if ((fs = fs_name(part)) == NULL)
			fs = "cannot be read";
		printf("    %s: type %02x, %u MB, %s\n", part, e[4],
		    (unsigned)(le32(e + 12) / (1048576 / SECTOR)), fs);
	}
}

static void
usage(void)
{
	fprintf(stderr, "usage: %s [-t seconds] -s signature disk ...\n"
	    "       %s -g disk\n"
	    "       %s -r device\n"
	    "       %s -z device\n"
	    "       %s -l disk ...\n", progname, progname, progname, progname,
	    progname);
	exit(2);
}

int
main(int argc, char **argv)
{
	const char *sig_arg = NULL, *fs;
	int c, i, get = 0, list = 0, root = 0, pool = 0, seconds = 0;
	char name[POOL_NAME_MAX];
	unsigned char mbr[SECTOR];
	unsigned long sig;
	time_t end;
	char *p;

	while ((c = getopt(argc, argv, "glrs:t:z")) != -1) {
		switch (c) {
		case 'g':	get = 1; break;
		case 'l':	list = 1; break;
		case 'r':	root = 1; break;
		case 's':	sig_arg = optarg; break;
		case 't':	seconds = atoi(optarg); break;
		case 'z':	pool = 1; break;
		default:	usage();
		}
	}
	argc -= optind;
	argv += optind;
	if (argc == 0 || get + list + root + pool + (sig_arg != NULL) != 1)
		usage();

	if (get) {
		if (argc != 1)
			usage();
		if (read_mbr(argv[0], mbr) != 0) {
			fprintf(stderr, "%s: %s has no MBR\n", progname,
			    argv[0]);
			return 1;
		}
		printf("%08x\n", (unsigned)le32(mbr + MBR_SIG_OFF));
		return 0;
	}

	if (pool) {
		if (argc != 1)
			usage();
		if (zfs_pool(argv[0], name) != 0) {
			fprintf(stderr, "%s: %s has no ZFS pool\n", progname,
			    argv[0]);
			return 1;
		}
		printf("%s\n", name);
		return 0;
	}

	if (list) {
		for (i = 0; i < argc; i++)
			list_disk(argv[i]);
		return 0;
	}

	if (root) {
		if (argc != 1)
			usage();
		if ((fs = fs_name(argv[0])) == NULL) {
			printf("%s cannot be read: %s\n", argv[0],
			    strerror(errno));
			return 1;
		}
		if (strcmp(fs, "MINIX 3") == 0) {
			printf("mfs\n");
			return 0;
		}
		if (strcmp(fs, "UFS1") == 0 || strcmp(fs, "UFS2") == 0) {
			printf("ufs\n");
			return 0;
		}
		if (strcmp(fs, "ZFS") == 0) {
			printf("zfs\n");
			return 0;
		}
		printf("%s has no MINIX 3, UFS or ZFS file system (it has: %s)\n",
		    argv[0], fs);
		return 1;
	}

	errno = 0;
	sig = strtoul(sig_arg, &p, 16);
	if (*sig_arg == '\0' || *p != '\0' || errno != 0 ||
	    sig > UINT32_MAX) {
		fprintf(stderr, "%s: bad signature: %s\n", progname, sig_arg);
		return 2;
	}
	end = time(NULL) + seconds;
	for (;;) {
		if ((i = find_disk((uint32_t)sig, argv, argc)) >= 0) {
			printf("%s\n", argv[i]);
			return 0;
		}
		if (time(NULL) >= end)
			return 1;
		sleep(1);
	}
}
