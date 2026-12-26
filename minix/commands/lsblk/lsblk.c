/*
 * lsblk: list the block devices (disks, partitions, RAM disks and vnd
 * disks) of /dev in a tree, with their sizes, types, file systems and
 * mount points. The options and the columns are those of the lsblk of
 * Linux util-linux, where MINIX-CS has the same data.
 *
 * The data comes from three sources:
 *  - devfs: a block device node in /dev for each disk and partition that
 *    exists. The names are the FreeBSD names ("vtbd0", the slice "vtbd0s1",
 *    the sub-partition "vtbd0s1a"); the name gives the parent.
 *    The links in /dev/minix give the MINIX names ("c0d0p0").
 *  - the device: DIOCGETP gives the start and the size; the first blocks
 *    give the file system, its label and UUID, and the partition table.
 *    A ZFS device has the name and the GUID of its pool in the nvlist of
 *    its first vdev label.
 *  - the mount table (getmntinfo): a mount point whose st_dev is the
 *    device number of the node.
 */
#include <sys/types.h>
#include <sys/ioctl.h>
#include <sys/ioc_disk.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <minix/partition.h>

#include <ctype.h>
#include <dirent.h>
#include <err.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define DEV_DIR		"/dev"
#define MINIX_DIR	"/dev/minix"
#define SECTOR		512
#define MAX_COLUMNS	32

#define MBR_TABLE	446	/* offset of the partition table in a sector */
#define MBR_ENTRIES	4
#define MBR_ENTRY_SIZE	16

/* The data of one block device. */
struct bdev {
	char		name[NAME_MAX + 1];	/* name in /dev */
	char		minix[NAME_MAX + 1];	/* name in /dev/minix, or "" */
	dev_t		rdev;
	int		have_geom;		/* TRUE if DIOCGETP worked */
	uint64_t	base;			/* byte offset on the disk */
	uint64_t	size;			/* bytes */
	const char	*type;			/* "disk", "part", "ram", ... */
	const char	*fstype;		/* file system, or NULL */
	char		label[64];		/* label of the file system */
	char		uuid[40];		/* UUID of the file system */
	const char	*pttype;		/* partition table, or NULL */
	int		parttype;		/* MBR type, or -1 */
	int		ro;			/* TRUE if read-only */
	const char	*mountpoint;		/* mount point, or NULL */
	int		have_fs;		/* TRUE if fssize etc. are valid */
	uint64_t	fssize, fsavail, fsused;

	int		parent;			/* index of the parent, or -1 */
	int		selected;		/* TRUE if the user named it */
};

static struct bdev *devs;
static int ndevs;

/* The options. */
static int opt_all, opt_bytes, opt_nodeps, opt_list, opt_noheadings;
static int opt_paths, opt_pairs, opt_ascii, opt_json;

/* The columns. */
enum col_id {
	C_NAME, C_KNAME, C_PATH, C_MINIX, C_MAJMIN, C_SIZE, C_RO, C_TYPE,
	C_FSTYPE, C_LABEL, C_FSSIZE, C_FSAVAIL, C_FSUSED, C_FSUSEP, C_PTTYPE,
	C_PARTTYPE, C_START, C_MOUNTPOINT, C_PKNAME, C_UUID
};

struct column {
	const char	*c_name;
	enum col_id	c_id;
	int		c_right;	/* TRUE: align to the right */
	const char	*c_help;
};

static const struct column columns[] = {
	{ "NAME",	C_NAME,		0, "device name" },
	{ "KNAME",	C_KNAME,	0, "device name in /dev" },
	{ "PATH",	C_PATH,		0, "path of the device node" },
	{ "MINIX",	C_MINIX,	0, "MINIX name (link in /dev/minix)" },
	{ "MAJ:MIN",	C_MAJMIN,	0, "major and minor device number" },
	{ "SIZE",	C_SIZE,		1, "size of the device" },
	{ "RO",		C_RO,		1, "read-only device" },
	{ "TYPE",	C_TYPE,		0, "device type" },
	{ "FSTYPE",	C_FSTYPE,	0, "file system type" },
	{ "LABEL",	C_LABEL,	0, "file system label" },
	{ "UUID",	C_UUID,		0, "file system UUID (the pool GUID "
					   "for ZFS)" },
	{ "FSSIZE",	C_FSSIZE,	1, "size of the mounted file system" },
	{ "FSAVAIL",	C_FSAVAIL,	1, "available space of the mounted "
					   "file system" },
	{ "FSUSED",	C_FSUSED,	1, "used space of the mounted "
					   "file system" },
	{ "FSUSE%",	C_FSUSEP,	1, "use of the mounted file system "
					   "in percent" },
	{ "PTTYPE",	C_PTTYPE,	0, "partition table type" },
	{ "PARTTYPE",	C_PARTTYPE,	0, "MBR partition type" },
	{ "START",	C_START,	1, "start sector on the disk" },
	{ "MOUNTPOINT",	C_MOUNTPOINT,	0, "where the device is mounted" },
	{ "PKNAME",	C_PKNAME,	0, "name of the parent device" },
};
#define NR_COLUMN_TYPES	(sizeof(columns) / sizeof(columns[0]))

static const enum col_id default_cols[] = {
	C_NAME, C_MAJMIN, C_SIZE, C_RO, C_TYPE, C_MOUNTPOINT
};
static const enum col_id fs_cols[] = {
	C_NAME, C_FSTYPE, C_LABEL, C_UUID, C_FSAVAIL, C_FSUSEP, C_MOUNTPOINT
};

static const struct column *out_cols[MAX_COLUMNS];
static int nout_cols;

static void
usage(void)
{
	size_t i;

	fprintf(stderr,
	    "usage: lsblk [-abdfiJlnpP] [-o list] [device ...]\n"
	    "  -a  also list the devices that have no size\n"
	    "  -b  print sizes in bytes\n"
	    "  -d  do not list the partitions\n"
	    "  -f  list the file systems\n"
	    "  -i  use ASCII characters for the tree\n"
	    "  -l  list, not a tree\n"
	    "  -n  do not print the headings\n"
	    "  -o  columns to print; \"+LIST\" adds to the default columns\n"
	    "  -p  print the full paths of the devices\n"
	    "  -P  print KEY=\"value\" pairs\n"
	    "columns:\n");
	for (i = 0; i < NR_COLUMN_TYPES; i++)
		fprintf(stderr, "  %-11s %s\n", columns[i].c_name,
		    columns[i].c_help);
	exit(1);
}

static void
add_col(enum col_id id)
{
	size_t i;

	if (nout_cols >= MAX_COLUMNS)
		errx(1, "too many columns");
	for (i = 0; i < NR_COLUMN_TYPES; i++) {
		if (columns[i].c_id == id) {
			out_cols[nout_cols++] = &columns[i];
			return;
		}
	}
}

static void
add_cols(const enum col_id *ids, size_t n)
{
	size_t i;

	for (i = 0; i < n; i++)
		add_col(ids[i]);
}

/* Add the columns of a comma-separated list of column names. */
static void
parse_cols(const char *list)
{
	char *copy, *s, *word;
	size_t i;

	if ((copy = strdup(list)) == NULL)
		err(1, NULL);
	for (s = copy; (word = strsep(&s, ",")) != NULL; ) {
		if (*word == '\0')
			continue;
		for (i = 0; i < NR_COLUMN_TYPES; i++)
			if (strcasecmp(word, columns[i].c_name) == 0)
				break;
		if (i == NR_COLUMN_TYPES)
			errx(1, "unknown column: %s", word);
		add_col(columns[i].c_id);
	}
	free(copy);
}

/*
 * Compare two names so that the numbers in them sort by value: "vtbd2"
 * comes before "vtbd10".
 */
static int
namecmp(const char *a, const char *b)
{
	unsigned long na, nb;
	char *ea, *eb;

	while (*a != '\0' && *b != '\0') {
		if (isdigit((unsigned char)*a) && isdigit((unsigned char)*b)) {
			na = strtoul(a, &ea, 10);
			nb = strtoul(b, &eb, 10);
			if (na != nb)
				return na < nb ? -1 : 1;
			a = ea;
			b = eb;
			continue;
		}
		if (*a != *b)
			return (unsigned char)*a - (unsigned char)*b;
		a++;
		b++;
	}
	return (unsigned char)*a - (unsigned char)*b;
}

static int
bdev_cmp(const void *a, const void *b)
{

	return namecmp(((const struct bdev *)a)->name,
	    ((const struct bdev *)b)->name);
}

/*
 * Return the length of the name of the parent of a device: "vtbd0s1a" has
 * the parent "vtbd0s1", and "vtbd0s1" and "vtbd0p1" (a partition of a GUID
 * partition table) have the parent "vtbd0". Return 0 if the name is not the
 * name of a partition.
 */
static size_t
parent_len(const char *name)
{
	size_t len, i;

	len = strlen(name);
	/* A sub-partition: a slice name and one letter. */
	if (len > 0 && name[len - 1] >= 'a' && name[len - 1] <= 'h') {
		i = len - 1;
		if (i > 0 && isdigit((unsigned char)name[i - 1])) {
			while (i > 0 && isdigit((unsigned char)name[i - 1]))
				i--;
			if (i > 0 && name[i - 1] == 's')
				return len - 1;
		}
		return 0;
	}
	/* A slice or a GPT partition: a disk name, "s" or "p" and a number. */
	i = len;
	while (i > 0 && isdigit((unsigned char)name[i - 1]))
		i--;
	if (i == len || i < 2 || (name[i - 1] != 's' && name[i - 1] != 'p') ||
	    !isdigit((unsigned char)name[i - 2]))
		return 0;
	return i - 1;
}

static int
find_dev(const char *name, size_t len)
{
	int i;

	for (i = 0; i < ndevs; i++)
		if (strlen(devs[i].name) == len &&
		    strncmp(devs[i].name, name, len) == 0)
			return i;
	return -1;
}

/* Read 'len' bytes at byte offset 'off' of a device. */
static int
read_at(int fd, off_t off, void *buf, size_t len)
{

	return pread(fd, buf, len, off) == (ssize_t)len ? 0 : -1;
}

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

static void set_label(struct bdev *, const unsigned char *, size_t);

static uint32_t
be32(const unsigned char *p)
{

	return ((uint32_t)p[0] << 24) | (p[1] << 16) | (p[2] << 8) | p[3];
}

/* Write 16 bytes as a UUID: 8-4-4-4-12 hexadecimal digits. */
static void
set_uuid16(struct bdev *d, const unsigned char *p)
{
	static const int dash[] = { 4, 6, 8, 10 };
	size_t n;
	int i, j;

	for (i = j = n = 0; i < 16; i++) {
		if (j < 4 && i == dash[j]) {
			d->uuid[n++] = '-';
			j++;
		}
		snprintf(d->uuid + n, sizeof(d->uuid) - n, "%02x", p[i]);
		n += 2;
	}
}

/*
 * ZFS: the first vdev label is at the start of the device. Its nvlist,
 * in XDR (big-endian), starts at 16 KB and has the pool name ("name") and
 * the pool GUID ("pool_guid"). Each pair has its encoded size, the name, the
 * data type, the number of elements and the value.
 */
#define ZFS_NVLIST	16384
#define ZFS_NVSIZE	(112 * 1024)
#define DATA_TYPE_UINT64 8
#define DATA_TYPE_STRING 9

static int
probe_zfs(struct bdev *d, int fd)
{
	unsigned char *nv, *p, *end, *pair;
	uint32_t esize, nlen, type, vlen;
	int found = 0;

	if (d->size < 4 * 256 * 1024 || (nv = malloc(ZFS_NVSIZE)) == NULL)
		return 0;
	/* The header: XDR encoding (1); then the version and the flags. */
	if (read_at(fd, ZFS_NVLIST, nv, ZFS_NVSIZE) != 0 || nv[0] != 1 ||
	    be32(nv + 4) != 0) {
		free(nv);
		return 0;
	}
	end = nv + ZFS_NVSIZE;
	for (pair = nv + 12; pair + 16 <= end; pair += esize) {
		esize = be32(pair);
		if (esize == 0 || esize > (size_t)(end - pair) || esize < 16)
			break;
		p = pair + 8;
		nlen = be32(p);
		if (nlen > esize - 16)
			break;
		p += 4 + ((nlen + 3) & ~3U);
		if (p + 8 > pair + esize)
			break;
		type = be32(p);
		p += 8;
		if (type == DATA_TYPE_STRING && nlen == 4 &&
		    memcmp(pair + 12, "name", 4) == 0 && p + 4 <= pair + esize) {
			vlen = be32(p);
			if (vlen <= (size_t)(pair + esize - p - 4)) {
				set_label(d, p + 4, vlen);
				found = 1;
			}
		} else if (type == DATA_TYPE_UINT64 && nlen == 9 &&
		    memcmp(pair + 12, "pool_guid", 9) == 0 &&
		    p + 8 <= pair + esize) {
			snprintf(d->uuid, sizeof(d->uuid), "%llu",
			    ((unsigned long long)be32(p) << 32) | be32(p + 4));
		}
	}
	free(nv);
	if (found)
		d->fstype = "zfs_member";
	return found;
}

/* Copy a label of a fixed size, and remove the spaces at the end. */
static void
set_label(struct bdev *d, const unsigned char *p, size_t len)
{
	size_t i;

	if (len >= sizeof(d->label))
		len = sizeof(d->label) - 1;
	for (i = 0; i < len && p[i] != '\0'; i++)
		d->label[i] = isprint(p[i]) ? p[i] : '?';
	while (i > 0 && d->label[i - 1] == ' ')
		i--;
	d->label[i] = '\0';
}

/*
 * Find the file system or the partition table on a device from the magic
 * numbers in its first blocks.
 */
static void
probe_content(struct bdev *d, int fd)
{
	unsigned char buf[SECTOR];
	int i, parts;

	/* MINIX file system V3, ext2: the super block is at 1024. */
	if (read_at(fd, 1024, buf, SECTOR) == 0) {
		if (le16(buf + 24) == 0x4d5a) {
			d->fstype = "mfs";
			return;
		}
		if (le16(buf + 56) == 0xef53) {
			d->fstype = "ext2";
			set_label(d, buf + 120, 16);
			set_uuid16(d, buf + 104);
			return;
		}
	}
	/* ISO 9660: the primary volume descriptor is at 32768. */
	if (d->size >= 32768 + SECTOR &&
	    read_at(fd, 32768, buf, SECTOR) == 0 && buf[0] == 1 &&
	    memcmp(buf + 1, "CD001", 5) == 0) {
		d->fstype = "iso9660";
		set_label(d, buf + 40, 32);
		return;
	}
	/* UFS2: the super block is at 65536, the magic number at 1372. */
	if (d->size >= 65536 + 2 * SECTOR &&
	    read_at(fd, 65536 + 1024, buf, SECTOR) == 0 &&
	    le32(buf + 1372 - 1024) == 0x19540119) {
		d->fstype = "ufs";
		if (read_at(fd, 65536, buf, SECTOR) == 0)
			/* fs_id: two 32-bit words at 144, as blkid shows it. */
			snprintf(d->uuid, sizeof(d->uuid), "%08x%08x",
			    le32(buf + 144), le32(buf + 148));
		if (read_at(fd, 65536 + 512, buf, SECTOR) == 0)
			set_label(d, buf + 680 - 512, 32);
		return;
	}
	/* UFS1: the super block is at 8192. */
	if (d->size >= 8192 + 2 * SECTOR &&
	    read_at(fd, 8192 + 1024, buf, SECTOR) == 0 &&
	    le32(buf + 1372 - 1024) == 0x011954) {
		d->fstype = "ufs";
		return;
	}
	if (probe_zfs(d, fd))
		return;
	/* The first sector: a FAT boot sector or a partition table. */
	if (read_at(fd, 0, buf, SECTOR) != 0 ||
	    buf[510] != 0x55 || buf[511] != 0xaa)
		return;
	if (memcmp(buf + 82, "FAT32", 5) == 0) {
		d->fstype = "vfat";
		set_label(d, buf + 71, 11);
		snprintf(d->uuid, sizeof(d->uuid), "%04X-%04X",
		    le16(buf + 69), le16(buf + 67));
		return;
	}
	if (memcmp(buf + 54, "FAT1", 4) == 0) {
		d->fstype = "vfat";
		set_label(d, buf + 43, 11);
		snprintf(d->uuid, sizeof(d->uuid), "%04X-%04X",
		    le16(buf + 41), le16(buf + 39));
		return;
	}
	parts = 0;
	for (i = 0; i < MBR_ENTRIES; i++) {
		const unsigned char *e = buf + MBR_TABLE + i * MBR_ENTRY_SIZE;

		if (e[4] == 0xee) {
			/* The protective MBR of a GUID partition table. */
			d->pttype = "gpt";
			return;
		}
		if (e[4] != 0 && le32(e + 12) != 0)
			parts++;
	}
	if (parts > 0)
		d->pttype = "dos";
}

/*
 * Find the MBR type of a partition in the partition table of its parent:
 * the entry that starts at the sector of the partition.
 */
static void
probe_parttype(struct bdev *d)
{
	unsigned char buf[SECTOR];
	char path[PATH_MAX];
	struct bdev *p;
	uint32_t start;
	int fd, i;

	if (d->parent < 0 || !d->have_geom)
		return;
	p = &devs[d->parent];
	if (!p->have_geom)
		return;
	snprintf(path, sizeof(path), "%s/%s", DEV_DIR, p->name);
	if ((fd = open(path, O_RDONLY)) < 0)
		return;
	if (read_at(fd, 0, buf, SECTOR) == 0 &&
	    buf[510] == 0x55 && buf[511] == 0xaa) {
		start = (uint32_t)(d->base / SECTOR);
		for (i = 0; i < MBR_ENTRIES; i++) {
			const unsigned char *e =
			    buf + MBR_TABLE + i * MBR_ENTRY_SIZE;

			if (e[4] != 0 && le32(e + 8) == start) {
				d->parttype = e[4];
				break;
			}
		}
	}
	close(fd);
}

static const char *
dev_type(const char *name)
{

	if (parent_len(name) != 0)
		return "part";
	if (strncmp(name, "md", 2) == 0 || strcmp(name, "imgrd") == 0)
		return "ram";
	if (strncmp(name, "vnd", 3) == 0)
		return "vnd";
	return "disk";
}

/* Read the data of a device from its node. */
static void
probe_dev(struct bdev *d)
{
	struct part_geom geom;
	char path[PATH_MAX];
	int fd;

	snprintf(path, sizeof(path), "%s/%s", DEV_DIR, d->name);
	if ((fd = open(path, O_RDONLY)) < 0)
		return;
	if (ioctl(fd, DIOCGETP, &geom) == 0) {
		d->have_geom = 1;
		d->base = geom.base;
		d->size = geom.size;
		if (d->size > 0)
			probe_content(d, fd);
	}
	close(fd);
	/* A device that does not open for writing is read-only. */
	if ((fd = open(path, O_WRONLY)) >= 0)
		close(fd);
	else if (errno == EROFS)
		d->ro = 1;
}

/* Find the block device nodes in /dev. */
static void
scan_dev(void)
{
	char path[PATH_MAX];
	struct dirent *de;
	struct stat st;
	size_t cap;
	DIR *dir;

	if ((dir = opendir(DEV_DIR)) == NULL)
		err(1, "%s", DEV_DIR);
	cap = 0;
	while ((de = readdir(dir)) != NULL) {
		if (de->d_name[0] == '.')
			continue;
		snprintf(path, sizeof(path), "%s/%s", DEV_DIR, de->d_name);
		if (lstat(path, &st) < 0 || !S_ISBLK(st.st_mode))
			continue;
		if (ndevs == (int)cap) {
			cap = cap ? cap * 2 : 32;
			if ((devs = realloc(devs, cap * sizeof(*devs))) == NULL)
				err(1, NULL);
		}
		memset(&devs[ndevs], 0, sizeof(devs[ndevs]));
		strlcpy(devs[ndevs].name, de->d_name, sizeof(devs[ndevs].name));
		devs[ndevs].rdev = st.st_rdev;
		devs[ndevs].parttype = -1;
		devs[ndevs].parent = -1;
		ndevs++;
	}
	closedir(dir);
	qsort(devs, ndevs, sizeof(*devs), bdev_cmp);
}

/* Find the MINIX names: the links in /dev/minix. */
static void
scan_minix(void)
{
	char path[PATH_MAX], target[PATH_MAX];
	const char *base;
	struct dirent *de;
	ssize_t len;
	DIR *dir;
	int i;

	if ((dir = opendir(MINIX_DIR)) == NULL)
		return;
	while ((de = readdir(dir)) != NULL) {
		if (de->d_name[0] == '.')
			continue;
		snprintf(path, sizeof(path), "%s/%s", MINIX_DIR, de->d_name);
		if ((len = readlink(path, target, sizeof(target) - 1)) < 0)
			continue;
		target[len] = '\0';
		base = strrchr(target, '/');
		base = base ? base + 1 : target;
		if ((i = find_dev(base, strlen(base))) >= 0)
			strlcpy(devs[i].minix, de->d_name,
			    sizeof(devs[i].minix));
	}
	closedir(dir);
}

/*
 * Find the mount points. The files of a file system on a block device have
 * the device number of the device as their st_dev.
 */
static void
scan_mounts(void)
{
	struct statvfs *mnt;
	struct stat st;
	int n, i, j;

	if ((n = getmntinfo(&mnt, MNT_NOWAIT)) <= 0)
		return;
	for (i = 0; i < n; i++) {
		if (stat(mnt[i].f_mntonname, &st) < 0)
			continue;
		for (j = 0; j < ndevs; j++) {
			struct bdev *d = &devs[j];

			if (d->mountpoint != NULL || d->rdev != st.st_dev)
				continue;
			d->mountpoint = mnt[i].f_mntonname;
			d->have_fs = 1;
			d->fssize = (uint64_t)mnt[i].f_blocks * mnt[i].f_frsize;
			d->fsavail =
			    (uint64_t)mnt[i].f_bavail * mnt[i].f_frsize;
			d->fsused = (uint64_t)(mnt[i].f_blocks -
			    mnt[i].f_bfree) * mnt[i].f_frsize;
			if (d->fstype == NULL)
				d->fstype = mnt[i].f_fstypename;
			break;
		}
	}
}

static void
link_parents(void)
{
	size_t len;
	int i;

	for (i = 0; i < ndevs; i++) {
		devs[i].type = dev_type(devs[i].name);
		if ((len = parent_len(devs[i].name)) != 0)
			devs[i].parent = find_dev(devs[i].name, len);
	}
}

/* Format a number of bytes as lsblk of Linux does: "20G", "1.5G". */
static void
human_size(char *buf, size_t len, uint64_t bytes)
{
	static const char units[] = "BKMGTPE";
	uint64_t whole, frac;
	int u;

	if (opt_bytes) {
		snprintf(buf, len, "%llu", (unsigned long long)bytes);
		return;
	}
	whole = bytes;
	frac = 0;
	for (u = 0; whole >= 1024 && units[u + 1] != '\0'; u++) {
		frac = whole % 1024;
		whole /= 1024;
	}
	/* One decimal, rounded to the nearest. */
	frac = (frac * 10 + 512) / 1024;
	if (frac == 10) {
		whole++;
		frac = 0;
	}
	if (frac != 0 && whole < 1000)
		snprintf(buf, len, "%llu.%llu%c", (unsigned long long)whole,
		    (unsigned long long)frac, units[u]);
	else
		snprintf(buf, len, "%llu%c", (unsigned long long)whole,
		    units[u]);
}

/* Return the text of a column for a device in a static buffer. */
static const char *
col_value(const struct bdev *d, enum col_id id)
{
	static char buf[PATH_MAX];

	buf[0] = '\0';
	switch (id) {
	case C_NAME:
		if (opt_paths)
			snprintf(buf, sizeof(buf), "%s/%s", DEV_DIR, d->name);
		else
			strlcpy(buf, d->name, sizeof(buf));
		break;
	case C_KNAME:
		strlcpy(buf, d->name, sizeof(buf));
		break;
	case C_PATH:
		snprintf(buf, sizeof(buf), "%s/%s", DEV_DIR, d->name);
		break;
	case C_MINIX:
		strlcpy(buf, d->minix, sizeof(buf));
		break;
	case C_MAJMIN:
		snprintf(buf, sizeof(buf), "%d:%d", (int)major(d->rdev),
		    (int)minor(d->rdev));
		break;
	case C_SIZE:
		if (d->have_geom)
			human_size(buf, sizeof(buf), d->size);
		break;
	case C_RO:
		strlcpy(buf, d->ro ? "1" : "0", sizeof(buf));
		break;
	case C_TYPE:
		strlcpy(buf, d->type, sizeof(buf));
		break;
	case C_FSTYPE:
		if (d->fstype != NULL)
			strlcpy(buf, d->fstype, sizeof(buf));
		break;
	case C_LABEL:
		strlcpy(buf, d->label, sizeof(buf));
		break;
	case C_UUID:
		strlcpy(buf, d->uuid, sizeof(buf));
		break;
	case C_FSSIZE:
		if (d->have_fs)
			human_size(buf, sizeof(buf), d->fssize);
		break;
	case C_FSAVAIL:
		if (d->have_fs)
			human_size(buf, sizeof(buf), d->fsavail);
		break;
	case C_FSUSED:
		if (d->have_fs)
			human_size(buf, sizeof(buf), d->fsused);
		break;
	case C_FSUSEP:
		if (d->have_fs && d->fssize > 0)
			snprintf(buf, sizeof(buf), "%llu%%",
			    (unsigned long long)((d->fsused * 100 +
			    d->fssize / 2) / d->fssize));
		break;
	case C_PTTYPE:
		if (d->pttype != NULL)
			strlcpy(buf, d->pttype, sizeof(buf));
		break;
	case C_PARTTYPE:
		if (d->parttype >= 0)
			snprintf(buf, sizeof(buf), "0x%02x", d->parttype);
		break;
	case C_START:
		if (d->have_geom && d->parent >= 0)
			snprintf(buf, sizeof(buf), "%llu",
			    (unsigned long long)(d->base / SECTOR));
		break;
	case C_MOUNTPOINT:
		if (d->mountpoint != NULL)
			strlcpy(buf, d->mountpoint, sizeof(buf));
		break;
	case C_PKNAME:
		if (d->parent >= 0)
			strlcpy(buf, devs[d->parent].name, sizeof(buf));
		break;
	}
	return buf;
}

/* The rows to print, in order, with the tree prefix of each. */
struct row {
	int	dev;
	char	*prefix;
};

static struct row *rows;
static int nrows;

static void
add_row(int dev, const char *prefix)
{

	if ((rows = realloc(rows, (nrows + 1) * sizeof(*rows))) == NULL ||
	    (rows[nrows].prefix = strdup(prefix)) == NULL)
		err(1, NULL);
	rows[nrows++].dev = dev;
}

/*
 * A device without size is not shown, if not -a. A RAM disk of unknown
 * size (the user cannot open it) is not shown either: it is usually empty.
 */
static int
visible(int i)
{
	const struct bdev *d = &devs[i];

	if (opt_all)
		return 1;
	if (d->have_geom)
		return d->size > 0;
	return strcmp(d->type, "ram") != 0;
}

/*
 * Add the rows of a device and of its children. 'indent' is the prefix of
 * the children of the parent: a bar for each parent that has more children
 * after this one.
 */
static void
add_tree(int dev, const char *indent, const char *branch)
{
	const char *bar, *mid, *last;
	char prefix[PATH_MAX], sub[PATH_MAX];
	int i, next;

	snprintf(prefix, sizeof(prefix), "%s%s", indent, branch);
	add_row(dev, opt_list ? "" : prefix);
	if (opt_nodeps)
		return;

	if (opt_ascii) {
		bar = "| ";
		mid = "|-";
		last = "`-";
	} else {
		bar = "\xe2\x94\x82 ";			/* U+2502 */
		mid = "\xe2\x94\x9c\xe2\x94\x80";	/* U+251C U+2500 */
		last = "\xe2\x94\x94\xe2\x94\x80";	/* U+2514 U+2500 */
	}
	/* The children of a node at the top have no bar of the parent. */
	snprintf(sub, sizeof(sub), "%s%s", indent,
	    *branch == '\0' ? "" : (strcmp(branch, mid) == 0 ? bar : "  "));

	for (i = 0; i < ndevs; i++) {
		if (devs[i].parent != dev || !visible(i))
			continue;
		for (next = i + 1; next < ndevs; next++)
			if (devs[next].parent == dev && visible(next))
				break;
		add_tree(i, sub, next < ndevs ? mid : last);
	}
}

/* Print a value in the KEY="value" form, with escapes for '"' and '\'. */
static void
print_pair(const char *key, const char *value)
{
	const char *p;

	printf("%s=\"", key);
	for (p = value; *p != '\0'; p++) {
		if (*p == '"' || *p == '\\')
			putchar('\\');
		putchar(*p);
	}
	putchar('"');
}

/* The number of characters that a UTF-8 string shows. */
static size_t
width(const char *s)
{
	size_t n;

	for (n = 0; *s != '\0'; s++)
		if (((unsigned char)*s & 0xc0) != 0x80)
			n++;
	return n;
}

/*
 * Print one line of the table: each cell in the width of its column, with
 * one space between the columns and no spaces at the end of the line.
 */
static void
print_line(const char *cells[], const size_t w[])
{
	size_t len, pad;
	int c;

	pad = 0;
	for (c = 0; c < nout_cols; c++) {
		len = width(cells[c]);
		if (out_cols[c]->c_right)
			pad += w[c] - len;
		if (len > 0) {
			printf("%*s%s", (int)pad, "", cells[c]);
			pad = 0;
		}
		if (!out_cols[c]->c_right)
			pad += w[c] - len;
		pad++;
	}
	putchar('\n');
}

static void
print_rows(void)
{
	static char text[MAX_COLUMNS][PATH_MAX];
	const char *cells[MAX_COLUMNS];
	size_t w[MAX_COLUMNS], len;
	const struct bdev *d;
	int r, c;

	/* The width of each column. */
	for (c = 0; c < nout_cols; c++)
		w[c] = opt_noheadings ? 0 : strlen(out_cols[c]->c_name);
	for (r = 0; r < nrows; r++) {
		d = &devs[rows[r].dev];
		for (c = 0; c < nout_cols; c++) {
			len = width(col_value(d, out_cols[c]->c_id));
			if (out_cols[c]->c_id == C_NAME)
				len += width(rows[r].prefix);
			if (len > w[c])
				w[c] = len;
		}
	}

	if (!opt_noheadings && !opt_pairs) {
		for (c = 0; c < nout_cols; c++)
			cells[c] = out_cols[c]->c_name;
		print_line(cells, w);
	}

	for (r = 0; r < nrows; r++) {
		d = &devs[rows[r].dev];
		if (opt_pairs) {
			for (c = 0; c < nout_cols; c++) {
				if (c > 0)
					putchar(' ');
				print_pair(out_cols[c]->c_name,
				    col_value(d, out_cols[c]->c_id));
			}
			putchar('\n');
			continue;
		}
		for (c = 0; c < nout_cols; c++) {
			snprintf(text[c], sizeof(text[c]), "%s%s",
			    out_cols[c]->c_id == C_NAME ? rows[r].prefix : "",
			    col_value(d, out_cols[c]->c_id));
			cells[c] = text[c];
		}
		print_line(cells, w);
	}
}

/* Print a JSON string, or null for an empty value. */
static void
print_json_string(const char *s)
{
	const char *p;

	if (*s == '\0') {
		fputs("null", stdout);
		return;
	}
	putchar('"');
	for (p = s; *p != '\0'; p++) {
		if (*p == '"' || *p == '\\')
			printf("\\%c", *p);
		else if ((unsigned char)*p < 0x20)
			printf("\\u%04x", (unsigned char)*p);
		else
			putchar(*p);
	}
	putchar('"');
}

/*
 * Print one device as a JSON object, with the keys in lower case as the
 * lsblk of Linux writes them. In a tree, the partitions of the device are
 * in "children".
 */
static void
print_json_dev(int dev, int depth)
{
	char key[32];
	int c, i, first;
	size_t k;

	printf("%*s{", depth * 3, "");
	for (c = 0; c < nout_cols; c++) {
		for (k = 0; out_cols[c]->c_name[k] != '\0' &&
		    k < sizeof(key) - 1; k++)
			key[k] = tolower((unsigned char)out_cols[c]->c_name[k]);
		key[k] = '\0';
		printf("%s\"%s\": ", c > 0 ? ", " : "", key);
		print_json_string(col_value(&devs[dev], out_cols[c]->c_id));
	}
	if (!opt_list && !opt_nodeps) {
		first = 1;
		for (i = 0; i < ndevs; i++) {
			if (devs[i].parent != dev || !visible(i))
				continue;
			printf(",\n");
			if (first)
				printf("%*s\"children\": [\n", depth * 3 + 3, "");
			first = 0;
			print_json_dev(i, depth + 2);
		}
		if (!first)
			printf("\n%*s]", depth * 3 + 3, "");
	}
	putchar('}');
}

/* Print the rows as {"blockdevices": [...]} (option -J). */
static void
print_json(void)
{
	int r, n;

	printf("{\n   \"blockdevices\": [\n");
	for (r = n = 0; r < nrows; r++) {
		/* In a tree, the partitions are in the object of their disk. */
		if (!opt_list && rows[r].prefix[0] != '\0')
			continue;
		printf("%s", n++ > 0 ? ",\n" : "");
		print_json_dev(rows[r].dev, 2);
	}
	printf("\n   ]\n}\n");
}

/* Mark the device that a name on the command line gives. */
static void
select_dev(const char *arg)
{
	struct stat st;
	int i;

	if (stat(arg, &st) < 0)
		err(1, "%s", arg);
	if (!S_ISBLK(st.st_mode))
		errx(1, "%s: not a block device", arg);
	for (i = 0; i < ndevs; i++) {
		if (devs[i].rdev == st.st_rdev) {
			devs[i].selected = 1;
			return;
		}
	}
	errx(1, "%s: not a device in %s", arg, DEV_DIR);
}

/* TRUE if the locale uses UTF-8, so that the tree can use line characters. */
static int
utf8_locale(void)
{
	const char *s;

	if ((s = getenv("LC_ALL")) == NULL || *s == '\0')
		if ((s = getenv("LC_CTYPE")) == NULL || *s == '\0')
			s = getenv("LANG");
	return s != NULL && (strcasestr(s, "UTF-8") != NULL ||
	    strcasestr(s, "utf8") != NULL);
}

int
main(int argc, char *argv[])
{
	const char *cols;
	int ch, i, fs;

	cols = NULL;
	fs = 0;
	while ((ch = getopt(argc, argv, "abdfiJlno:pP")) != -1) {
		switch (ch) {
		case 'a': opt_all = 1; break;
		case 'b': opt_bytes = 1; break;
		case 'd': opt_nodeps = 1; break;
		case 'f': fs = 1; break;
		case 'i': opt_ascii = 1; break;
		case 'J': opt_json = 1; break;
		case 'l': opt_list = 1; break;
		case 'n': opt_noheadings = 1; break;
		case 'o': cols = optarg; break;
		case 'p': opt_paths = 1; break;
		case 'P': opt_pairs = 1; opt_list = 1; break;
		default: usage();
		}
	}
	argc -= optind;
	argv += optind;

	if (!utf8_locale())
		opt_ascii = 1;

	if (cols != NULL && *cols != '+') {
		parse_cols(cols);
	} else {
		if (fs)
			add_cols(fs_cols, sizeof(fs_cols) / sizeof(fs_cols[0]));
		else
			add_cols(default_cols,
			    sizeof(default_cols) / sizeof(default_cols[0]));
		if (cols != NULL)
			parse_cols(cols + 1);
	}

	scan_dev();
	link_parents();
	for (i = 0; i < ndevs; i++)
		probe_dev(&devs[i]);
	for (i = 0; i < ndevs; i++)
		probe_parttype(&devs[i]);
	scan_minix();
	scan_mounts();

	for (i = 0; i < argc; i++)
		select_dev(argv[i]);

	for (i = 0; i < ndevs; i++) {
		if (argc > 0 ? !devs[i].selected :
		    (devs[i].parent >= 0 || !visible(i)))
			continue;
		add_tree(i, "", "");
	}
	if (opt_json)
		print_json();
	else
		print_rows();
	return 0;
}
