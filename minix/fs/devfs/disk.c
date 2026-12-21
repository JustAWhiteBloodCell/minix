/*
 * The nodes of the disks. When a disk driver starts, devfs opens each drive
 * of the driver and each partition of the drive, and adds a node for each
 * drive and partition that exists. The names are the FreeBSD names: the
 * disk "vtbd0", the slices (MBR partitions) "vtbd0s1" to "vtbd0s4", and the
 * BSD partitions (MINIX sub-partitions) "vtbd0s1a" to "vtbd0s1d".
 */
#include "devfs.h"
#include <minix/bdev.h>
#include <minix/drvlib.h>
#include <minix/partition.h>
#include <sys/ioc_disk.h>
#include <string.h>

#define MAX_DISKS	32
#define DISK_MODE	(S_IFBLK | 0640)
#define DISK_GID	0		/* operator */

/* The units that the disks have. */
static struct disk {
	int		d_major;	/* 0: the slot is free */
	const char	*d_name;
	int		d_unit;
} disks[MAX_DISKS];

static int
unit_used(const char *name, int unit)
{
	int i;

	for (i = 0; i < MAX_DISKS; i++)
		if (disks[i].d_major != 0 && disks[i].d_unit == unit &&
		    !strcmp(disks[i].d_name, name))
			return TRUE;
	return FALSE;
}

/*
 * Give the lowest free unit of a name to a disk of a major.
 */
static int
unit_take(int major, const char *name)
{
	int i, unit;

	for (unit = 0; unit_used(name, unit); unit++)
		;
	for (i = 0; i < MAX_DISKS; i++) {
		if (disks[i].d_major == 0) {
			disks[i].d_major = major;
			disks[i].d_name = name;
			disks[i].d_unit = unit;
			return unit;
		}
	}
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

static void
add_disk(int major, int minor, const char *name)
{

	(void)node_add(name, DISK_MODE, 0, DISK_GID, makedev(major, minor),
	    NULL, major);
}

/*
 * Add the nodes of the drives of a disk driver.
 */
void
disk_probe(int major, const char *label)
{
	char name[NAME_MAX + 1], pname[NAME_MAX + 1], sname[NAME_MAX + 1];
	const struct disk_kind *dk;
	size_t i, len;
	int d, p, s, unit, minor;

	dk = NULL;
	for (i = 0; i < nr_disk_kinds; i++) {
		len = strlen(disk_kinds[i].dk_prefix);
		if (!strncmp(label, disk_kinds[i].dk_prefix, len) &&
		    (label[len] == '\0' || label[len] == '_')) {
			dk = &disk_kinds[i];
			break;
		}
	}
	if (dk == NULL)
		return;

	bdev_driver(makedev(major, 0), (char *)label);

	for (d = 0; d < dk->dk_drives; d++) {
		minor = d * DEV_PER_DRIVE;
		/* The open of the drive reads its partition table. */
		if (bdev_open(makedev(major, minor), BDEV_R_BIT) != OK)
			continue;

		if ((unit = unit_take(major, dk->dk_name)) < 0) {
			(void)bdev_close(makedev(major, minor));
			break;
		}
		snprintf(name, sizeof(name), "%s%d", dk->dk_name, unit);
		add_disk(major, minor, name);

		for (p = 0; p < NR_PARTITIONS; p++) {
			minor = d * DEV_PER_DRIVE + 1 + p;
			if (!exists(makedev(major, minor)))
				continue;
			snprintf(pname, sizeof(pname), "%ss%d", name, p + 1);
			add_disk(major, minor, pname);

			for (s = 0; s < NR_PARTITIONS; s++) {
				minor = MINOR_d0p0s0 + d * SUB_PER_DRIVE +
				    p * NR_PARTITIONS + s;
				if (!exists(makedev(major, minor)))
					continue;
				snprintf(sname, sizeof(sname), "%s%c", pname,
				    'a' + s);
				add_disk(major, minor, sname);
			}
		}

		(void)bdev_close(makedev(major, d * DEV_PER_DRIVE));
	}
}

/*
 * Free the units of the disks of a major.
 */
void
disk_forget(int major)
{
	int i;

	for (i = 0; i < MAX_DISKS; i++)
		if (disks[i].d_major == major)
			disks[i].d_major = 0;
}
