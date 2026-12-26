/*
 * The nodes of the disks. When a disk driver starts, devfs opens each drive
 * of the driver and each partition of the drive, and adds a node for each
 * drive and partition that exists. The names are the FreeBSD names: the
 * disk "vtbd0", the slices (MBR partitions) "vtbd0s1" to "vtbd0s4", and the
 * BSD partitions (MINIX sub-partitions) "vtbd0s1a" to "vtbd0s1d".
 *
 * The unit of a disk is the instance of its driver (the number at the end
 * of the label) times the drives of the driver, plus the drive. Thus a disk
 * keeps its name when other drivers start or stop.
 *
 * A partition table can change while the driver runs (partition(8) on a
 * vnd disk). A lookup of a name that is not there, but starts with the
 * name of a disk, makes devfs probe the drives of that disk again.
 */
#include "devfs.h"
#include <minix/bdev.h>
#include <minix/drvlib.h>
#include <minix/partition.h>
#include <sys/ioc_disk.h>
#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#define DISK_MODE	(S_IFBLK | 0640)
#define DISK_GID	0		/* operator */

/* The disk driver of each major, or NULL. */
static struct {
	const struct disk_kind	*dd_kind;
	int			dd_first_unit;
} drivers[NR_DEVICES];

/*
 * Return the MINIX controller number of a disk major (CTRLR() of
 * <minix/dmap.h>), or -1 if the major is not a disk controller major.
 */
static int
controller(int major)
{
	int c;

	for (c = 0; c < 4; c++)
		if (CTRLR(c) == major)
			return c;
	return -1;
}

/*
 * Return TRUE if the device opens and has a size that is not zero.
 */
static int
exists(dev_t dev)
{
	struct part_geom part;
	int r;

	if (bdev_open(dev, BDEV_R_BIT) != OK)
		return FALSE;
	r = bdev_ioctl(dev, DIOCGETP, &part, NONE);
	(void)bdev_close(dev);
	return (r == OK && part.size > 0);
}

/*
 * Add the node of a disk or partition, and the link to it with the MINIX
 * name ("minix/c0d0p1"). The MINIX name does not depend on the driver: the
 * file system table of a disk image uses it, so that the image starts with
 * a virtio, AHCI or NVMe disk.
 */
static void
add_disk(int major, int minor, const char *name, const char *minix_name)
{
	char path[PATH_MAX], target[PATH_MAX];
	int c;

	(void)node_add(name, DISK_MODE, 0, DISK_GID, makedev(major, minor),
	    NULL, major);

	if ((c = controller(major)) < 0)
		return;
	snprintf(path, sizeof(path), "minix/c%d%s", c, minix_name);
	snprintf(target, sizeof(target), "../%s", name);
	(void)node_add(path, S_IFLNK | 0755, 0, 0, NO_DEV, target, major);
}

/*
 * Tell if a drive has a GUID partition table: its MBR is a protective MBR,
 * with a partition of type 0xEE.
 */
static int
has_gpt(dev_t dev)
{
	static char mbr[512];
	int i;

	if (bdev_read(dev, 0, mbr, sizeof(mbr), BDEV_NOFLAGS) != sizeof(mbr) ||
	    (u8_t)mbr[510] != 0x55 || (u8_t)mbr[511] != 0xAA)
		return 0;
	for (i = 0; i < NR_PARTITIONS; i++)
		if ((u8_t)mbr[PART_TABLE_OFF + i * 16 + 4] == 0xEE)
			return 1;
	return 0;
}

/*
 * Add the nodes of the partitions of a drive with a GUID partition table,
 * with the FreeBSD names "ada0p1" and up. The driver gives the partitions 1
 * to 4 the devices of the primary partitions, and the partitions 5 to 20 the
 * devices of the sub-partitions (libblockdriver, gpt_partition()).
 */
static void
probe_gpt(int major, int d, const char *name)
{
	char pname[NAME_MAX + 1], mname[NAME_MAX + 1];
	int n, minor;

	for (n = 0; n < NR_PARTITIONS + SUB_PER_DRIVE; n++) {
		if (n < NR_PARTITIONS) {
			minor = d * DEV_PER_DRIVE + 1 + n;
			snprintf(mname, sizeof(mname), "d%dp%d", d, n);
		} else {
			minor = MINOR_d0p0s0 + d * SUB_PER_DRIVE +
			    n - NR_PARTITIONS;
			snprintf(mname, sizeof(mname), "d%dp%ds%d", d,
			    (n - NR_PARTITIONS) / NR_PARTITIONS,
			    (n - NR_PARTITIONS) % NR_PARTITIONS);
		}
		if (!exists(makedev(major, minor)))
			continue;
		snprintf(pname, sizeof(pname), "%sp%d", name, n + 1);
		add_disk(major, minor, pname, mname);
	}
}

/*
 * Add the nodes of drive d of the disk driver of a major, and of the
 * partitions of the drive.
 */
static void
probe_drive(int major, int d)
{
	char name[NAME_MAX + 1], pname[NAME_MAX + 1], sname[NAME_MAX + 1];
	char mname[NAME_MAX + 1];
	int p, s, minor;

	minor = d * DEV_PER_DRIVE;
	/* The open of the drive reads its partition table. */
	if (bdev_open(makedev(major, minor), BDEV_R_BIT) != OK)
		return;

	snprintf(name, sizeof(name), "%s%d", drivers[major].dd_kind->dk_name,
	    drivers[major].dd_first_unit + d);
	snprintf(mname, sizeof(mname), "d%d", d);
	add_disk(major, minor, name, mname);

	if (has_gpt(makedev(major, minor))) {
		probe_gpt(major, d, name);
		(void)bdev_close(makedev(major, minor));
		return;
	}

	for (p = 0; p < NR_PARTITIONS; p++) {
		minor = d * DEV_PER_DRIVE + 1 + p;
		if (!exists(makedev(major, minor)))
			continue;
		snprintf(pname, sizeof(pname), "%ss%d", name, p + 1);
		snprintf(mname, sizeof(mname), "d%dp%d", d, p);
		add_disk(major, minor, pname, mname);

		for (s = 0; s < NR_PARTITIONS; s++) {
			minor = MINOR_d0p0s0 + d * SUB_PER_DRIVE +
			    p * NR_PARTITIONS + s;
			if (!exists(makedev(major, minor)))
				continue;
			snprintf(sname, sizeof(sname), "%s%c", pname, 'a' + s);
			snprintf(mname, sizeof(mname), "d%dp%ds%d", d, p, s);
			add_disk(major, minor, sname, mname);
		}
	}

	(void)bdev_close(makedev(major, d * DEV_PER_DRIVE));
}

/*
 * If a driver label is "PREFIX_N" or "PREFIXN" of a kind of disk driver,
 * return the kind, and the instance N in 'instance'.
 */
static const struct disk_kind *
find_kind(const char *label, int *instance)
{
	const char *p;
	size_t i, len;

	for (i = 0; i < nr_disk_kinds; i++) {
		len = strlen(disk_kinds[i].dk_prefix);
		if (strncmp(label, disk_kinds[i].dk_prefix, len))
			continue;
		p = label + len;
		if (*p == '_')
			p++;
		if (*p == '\0') {
			*instance = 0;
			return &disk_kinds[i];
		}
		if (!isdigit((unsigned char)*p))
			continue;
		*instance = atoi(p);
		return &disk_kinds[i];
	}
	return NULL;
}

/*
 * Add the nodes of the drives of a disk driver.
 */
void
disk_probe(int major, const char *label)
{
	const struct disk_kind *dk;
	int d, instance;

	if ((dk = find_kind(label, &instance)) == NULL)
		return;

	drivers[major].dd_kind = dk;
	drivers[major].dd_first_unit = instance * dk->dk_drives;

	bdev_driver(makedev(major, 0), (char *)label);

	for (d = 0; d < dk->dk_drives; d++)
		probe_drive(major, d);
}

/*
 * A lookup in the root directory did not find 'name'. If the name starts
 * with the name of a drive of a disk driver, probe the drive again: its
 * partition table can have changed.
 */
void
disk_lookup(const char *name)
{
	char drive[NAME_MAX + 1];
	const struct disk_kind *dk;
	size_t len;
	int major, d;

	for (major = 0; major < NR_DEVICES; major++) {
		if ((dk = drivers[major].dd_kind) == NULL)
			continue;
		for (d = 0; d < dk->dk_drives; d++) {
			snprintf(drive, sizeof(drive), "%s%d", dk->dk_name,
			    drivers[major].dd_first_unit + d);
			len = strlen(drive);
			if (!strncmp(name, drive, len) &&
			    (name[len] == '\0' || name[len] == 's' ||
			    name[len] == 'p')) {
				probe_drive(major, d);
				return;
			}
		}
	}
}

/*
 * Forget the disk driver of a major.
 */
void
disk_forget(int major)
{

	drivers[major].dd_kind = NULL;
}
