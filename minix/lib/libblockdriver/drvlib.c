/* IBM device driver utility functions.			Author: Kees J. Bot
 *								7 Dec 1995
 * Entry point:
 *   partition:	partition a disk to the partition table(s) on it.
 */

#include <minix/blockdriver.h>
#include <minix/drvlib.h>
#include <unistd.h>

/* Extended partition? */
#define ext_part(s)	((s) == 0x05 || (s) == 0x0F)

/* The partition of a protective MBR: the disk has a GUID partition table. */
#define GPT_PART	0xEE

static void parse_part_table(struct blockdriver *bdp, int device,
	int style, int atapi, u8_t *tmp_buf);

static void extpartition(struct blockdriver *bdp, int extdev,
	unsigned long extbase, u8_t *tmp_buf);

static int get_part_table(struct blockdriver *bdp, int device,
	unsigned long offset, struct part_entry *table, u8_t *tmp_buf);

static void sort(struct part_entry *table);

static void gpt_partition(struct blockdriver *bdp, int device,
	unsigned long base, unsigned long limit, u8_t *tmp_buf);

/*============================================================================*
 *				partition				      *
 *============================================================================*/
void partition(
	struct blockdriver *bdp,	/* device dependent entry points */
	int device,             	/* device to partition */
	int style,              	/* partitioning style: floppy, primary, sub. */
	int atapi               	/* atapi device */
)
{
/* This routine is called on first open to initialize the partition tables
 * of a device.
 */
  u8_t *tmp_buf;

  if ((*bdp->bdr_part)(device) == NULL)
	return;

  /* For multithreaded drivers, multiple partition() calls may be made on
   * different devices in parallel. Hence we need a separate temporary buffer
   * for each request.
   */
  if (!(tmp_buf = alloc_contig(CD_SECTOR_SIZE, AC_ALIGN4K, NULL)))
	panic("partition: unable to allocate temporary buffer");

  parse_part_table(bdp, device, style, atapi, tmp_buf);

  free_contig(tmp_buf, CD_SECTOR_SIZE);
}

/*============================================================================*
 *				parse_part_table			      *
 *============================================================================*/
static void parse_part_table(
	struct blockdriver *bdp,	/* device dependent entry points */
	int device,             	/* device to partition */
	int style,              	/* partitioning style: floppy, primary, sub. */
	int atapi,              	/* atapi device */
	u8_t *tmp_buf           	/* temporary buffer */
)
{
/* This routine reads and parses a partition table.  It may be called
 * recursively.  It makes sure that each partition falls safely within the
 * device's limits.  Depending on the partition style we are either making
 * floppy partitions, primary partitions or subpartitions.  Only primary
 * partitions are sorted, because they are shared with other operating
 * systems that expect this.
 */
  struct part_entry table[NR_PARTITIONS], *pe;
  int disk, par;
  struct device *dv;
  unsigned long base, limit, part_limit;

  /* Get the geometry of the device to partition */
  if ((dv = (*bdp->bdr_part)(device)) == NULL
				|| dv->dv_size == 0) return;
  base = (unsigned long)(dv->dv_base / SECTOR_SIZE);
  limit = base + (unsigned long)(dv->dv_size / SECTOR_SIZE);

  /* Read the partition table for the device. */
  if(!get_part_table(bdp, device, 0L, table, tmp_buf)) {
	  return;
  }

  /* A protective MBR: the partitions are in the GUID partition table. */
  if (style == P_PRIMARY) {
	for (par = 0; par < NR_PARTITIONS; par++) {
		if (table[par].sysind == GPT_PART) {
			gpt_partition(bdp, device, base, limit, tmp_buf);
			return;
		}
	}
  }

  /* Compute the device number of the first partition. */
  switch (style) {
  case P_FLOPPY:
	device += MINOR_fd0p0;
	break;
  case P_PRIMARY:
	sort(table);		/* sort a primary partition table */
	device += 1;
	break;
  case P_SUB:
	disk = device / DEV_PER_DRIVE;
	par = device % DEV_PER_DRIVE - 1;
	device = MINOR_d0p0s0 + (disk * NR_PARTITIONS + par) * NR_PARTITIONS;
  }

  /* Find an array of devices. */
  if ((dv = (*bdp->bdr_part)(device)) == NULL) return;

  /* Set the geometry of the partitions from the partition table. */
  for (par = 0; par < NR_PARTITIONS; par++, dv++) {
	/* Shrink the partition to fit within the device. */
	pe = &table[par];
	part_limit = pe->lowsec + pe->size;
	if (part_limit < pe->lowsec) part_limit = limit;
	if (part_limit > limit) part_limit = limit;
	if (pe->lowsec < base) pe->lowsec = base;
	if (part_limit < pe->lowsec) part_limit = pe->lowsec;

	dv->dv_base = (u64_t)pe->lowsec * SECTOR_SIZE;
	dv->dv_size = (u64_t)(part_limit - pe->lowsec) * SECTOR_SIZE;

	if (style == P_PRIMARY) {
		/* Each Minix primary partition can be subpartitioned. */
		if (pe->sysind == MINIX_PART)
			parse_part_table(bdp, device + par, P_SUB, atapi,
				tmp_buf);

		/* An extended partition has logical partitions. */
		if (ext_part(pe->sysind))
			extpartition(bdp, device + par, pe->lowsec, tmp_buf);
	}
  }
}

/*============================================================================*
 *				extpartition				      *
 *============================================================================*/
static void extpartition(
	struct blockdriver *bdp,	/* device dependent entry points */
	int extdev,             	/* extended partition to scan */
	unsigned long extbase,  	/* sector offset of the base ext. partition */
	u8_t *tmp_buf           	/* temporary buffer */
)
{
/* Extended partitions cannot be ignored alas, because people like to move
 * files to and from DOS partitions.  Avoid reading this code, it's no fun.
 */
  struct part_entry table[NR_PARTITIONS], *pe;
  int subdev, disk, par;
  struct device *dv;
  unsigned long offset, nextoffset;

  disk = extdev / DEV_PER_DRIVE;
  par = extdev % DEV_PER_DRIVE - 1;
  subdev = MINOR_d0p0s0 + (disk * NR_PARTITIONS + par) * NR_PARTITIONS;

  offset = 0;
  do {
	if (!get_part_table(bdp, extdev, offset, table, tmp_buf)) return;
	sort(table);

	/* The table should contain one logical partition and optionally
	 * another extended partition.  (It's a linked list.)
	 */
	nextoffset = 0;
	for (par = 0; par < NR_PARTITIONS; par++) {
		pe = &table[par];
		if (ext_part(pe->sysind)) {
			nextoffset = pe->lowsec;
		} else
		if (pe->sysind != NO_PART) {
			if ((dv = (*bdp->bdr_part)(subdev)) == NULL) return;

			dv->dv_base = (u64_t)(extbase + offset + pe->lowsec) *
								SECTOR_SIZE;
			dv->dv_size = (u64_t)pe->size * SECTOR_SIZE;

			/* Out of devices? */
			if (++subdev % NR_PARTITIONS == 0) return;
		}
	}
  } while ((offset = nextoffset) != 0);
}

/*============================================================================*
 *				get_part_table				      *
 *============================================================================*/
static int get_part_table(
	struct blockdriver *bdp,
	int device,
	unsigned long offset,    	/* sector offset to the table */
	struct part_entry *table,	/* four entries */
	u8_t *tmp_buf)           	/* temporary buffer */
{
/* Read the partition table for the device, return true iff there were no
 * errors.
 */
  iovec_t iovec1;
  u64_t position;
  int r;

  position = (u64_t)offset * SECTOR_SIZE;
  iovec1.iov_addr = (vir_bytes) tmp_buf;
  iovec1.iov_size = CD_SECTOR_SIZE;
  r = (*bdp->bdr_transfer)(device, FALSE /*do_write*/, position, SELF,
	&iovec1, 1, BDEV_NOFLAGS);
  if (r != CD_SECTOR_SIZE) {
	return 0;
  }
  if (tmp_buf[510] != 0x55 || tmp_buf[511] != 0xAA) {
	/* Invalid partition table. */
	return 0;
  }
  memcpy(table, (tmp_buf + PART_TABLE_OFF), NR_PARTITIONS * sizeof(table[0]));
  return 1;
}

/*===========================================================================*
 *				sort					     *
 *===========================================================================*/
static void sort(struct part_entry *table)
{
/* Sort a partition table. */
  struct part_entry *pe, tmp;
  int n = NR_PARTITIONS;

  do {
	for (pe = table; pe < table + NR_PARTITIONS-1; pe++) {
		if (pe[0].sysind == NO_PART
			|| (pe[0].lowsec > pe[1].lowsec
					&& pe[1].sysind != NO_PART)) {
			tmp = pe[0]; pe[0] = pe[1]; pe[1] = tmp;
		}
	}
  } while (--n > 0);
}

/*
 * GUID partition table (UEFI specification, chapter 5). The header is in the
 * second sector of the disk. The partitions 1 to 4 of the table get the
 * devices of the primary partitions, and the partitions 5 to GPT_DEVICES get
 * the devices of the sub-partitions, which a disk with a GPT does not use.
 */
#define GPT_DEVICES	(NR_PARTITIONS + SUB_PER_DRIVE)
#define GPT_SIGNATURE	"EFI PART"
#define GPT_HEADER_MIN	92		/* bytes of the header in version 1.0 */
#define GPT_MAX_ENTRIES	4096		/* more is not a table of a real disk */

static u32_t crc32_add(u32_t crc, const u8_t *p, size_t len)
{
/* Add bytes to a CRC-32 of the GPT (the CRC of IEEE 802.3, as zlib computes
 * it). A CRC starts with 0xFFFFFFFF, and its value is the complement.
 */
  int i;

  while (len-- > 0) {
	crc ^= *p++;
	for (i = 0; i < 8; i++)
		crc = (crc >> 1) ^ (0xEDB88320 & -(crc & 1));
  }
  return crc;
}

static u32_t get32(const u8_t *p)
{
  return p[0] | (p[1] << 8) | (p[2] << 16) | ((u32_t) p[3] << 24);
}

static u64_t get64(const u8_t *p)
{
  return get32(p) | ((u64_t) get32(p + 4) << 32);
}

/* Read the sector 'sector' of the device to 'buf'. */
static int read_sector(struct blockdriver *bdp, int device, u64_t sector,
	u8_t *tmp_buf, u8_t *buf)
{
  iovec_t iovec1;

  iovec1.iov_addr = (vir_bytes) tmp_buf;
  iovec1.iov_size = CD_SECTOR_SIZE;
  if ((*bdp->bdr_transfer)(device, FALSE /*do_write*/, sector * SECTOR_SIZE,
	SELF, &iovec1, 1, BDEV_NOFLAGS) != CD_SECTOR_SIZE)
	return 0;
  memcpy(buf, tmp_buf, SECTOR_SIZE);
  return 1;
}

/* Give the device of the partition with index 'n' (0 is partition 1). */
static struct device *gpt_device(struct blockdriver *bdp, int device, int n)
{
  int disk = device / DEV_PER_DRIVE;

  if (n < NR_PARTITIONS)
	return (*bdp->bdr_part)(device + 1 + n);
  return (*bdp->bdr_part)(MINOR_d0p0s0 + disk * SUB_PER_DRIVE +
	n - NR_PARTITIONS);
}

static void gpt_partition(
	struct blockdriver *bdp,
	int device,			/* the drive */
	unsigned long base,		/* the first sector of the drive */
	unsigned long limit,		/* the sector after the drive */
	u8_t *tmp_buf)			/* temporary buffer */
{
  u8_t header[SECTOR_SIZE], sector[SECTOR_SIZE], *entry;
  u8_t zero[16];
  u32_t header_size, entries, entry_size, crc, entries_crc;
  u64_t entries_lba, first, last, cur = (u64_t) -1;
  u64_t pos;
  struct device *dv;
  int n;

  /* Without a valid table, the drive has no partitions. */
  for (n = 0; n < GPT_DEVICES; n++) {
	if ((dv = gpt_device(bdp, device, n)) != NULL) {
		dv->dv_base = (u64_t) base * SECTOR_SIZE;
		dv->dv_size = 0;
	}
  }

  if (!read_sector(bdp, device, 1, tmp_buf, header) ||
	memcmp(header, GPT_SIGNATURE, 8) != 0)
	return;
  header_size = get32(header + 12);
  if (header_size < GPT_HEADER_MIN || header_size > SECTOR_SIZE)
	return;
  crc = get32(header + 16);
  memset(header + 16, 0, 4);
  if (~crc32_add(0xFFFFFFFF, header, header_size) != crc)
	return;
  entries_lba = get64(header + 72);
  entries = get32(header + 80);
  entry_size = get32(header + 84);
  entries_crc = get32(header + 88);
  if (entries > GPT_MAX_ENTRIES || entry_size < 128 ||
	entry_size > SECTOR_SIZE ||
	SECTOR_SIZE % entry_size != 0 || entries_lba < 2 ||
	entries_lba >= limit - base)
	return;

  /* The CRC covers all entries of the table, also the ones without a
   * device.
   */
  crc = 0xFFFFFFFF;
  for (pos = 0; pos < (u64_t) entries * entry_size; pos += SECTOR_SIZE) {
	size_t len = MIN(SECTOR_SIZE, (u64_t) entries * entry_size - pos);

	if (!read_sector(bdp, device, entries_lba + pos / SECTOR_SIZE,
		tmp_buf, sector))
		return;
	crc = crc32_add(crc, sector, len);
  }
  if (~crc != entries_crc)
	return;

  memset(zero, 0, sizeof(zero));
  for (n = 0; n < GPT_DEVICES && (u32_t) n < entries; n++) {
	pos = (u64_t) n * entry_size;
	if (pos / SECTOR_SIZE != cur) {
		cur = pos / SECTOR_SIZE;
		if (!read_sector(bdp, device, entries_lba + cur, tmp_buf,
			sector))
			return;
	}
	entry = sector + pos % SECTOR_SIZE;
	if (memcmp(entry, zero, 16) == 0)
		continue;		/* an unused entry */
	first = get64(entry + 32);
	last = get64(entry + 40);
	if (last < first || base + last >= limit)
		continue;
	if ((dv = gpt_device(bdp, device, n)) == NULL)
		continue;
	dv->dv_base = (base + first) * SECTOR_SIZE;
	dv->dv_size = (last - first + 1) * SECTOR_SIZE;
  }
}
