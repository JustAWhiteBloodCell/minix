/*
 * Check reads and writes of a block device of the nvme driver.
 *
 *	nvme_rw DEVICE write	write the patterns, read them back, and
 *				check the end of the device
 *	nvme_rw DEVICE verify	read the patterns and check them
 *
 * The file system of /dev sends the I/O of a block device through its block
 * cache: the driver gets vectors of cache blocks (blocktest checks other
 * buffers). Each region has a different size and kind of user buffer:
 * page aligned, inside a page, several buffers in one vector (writev and
 * readv), and one large transfer that the driver divides into several
 * commands. Each byte of a region has a value that depends on its
 * position on the device, so that a byte at a wrong position is found.
 *
 * The "verify" mode reads the regions again, for example after a restart of
 * the driver. The harness also reads the marker region from the disk image
 * on the host (MARKER_OFFSET, MARKER_SIZE, seed MARKER_SEED).
 *
 * The program writes a "FAIL:" line for each failure and exits with status
 * 1 if a check fails.
 */
#include <sys/types.h>
#include <sys/ioctl.h>
#include <sys/ioc_disk.h>
#include <sys/uio.h>
#include <minix/partition.h>

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define KB		1024
#define MB		(1024 * KB)

#define MARKER_OFFSET	(48 * MB)
#define MARKER_SIZE	(64 * KB)
#define MARKER_SEED	0x5a

struct region {
	const char *name;
	off_t offset;
	size_t size;
	size_t misalign;	/* offset of the buffer in a page */
	int vector;		/* use writev and readv with several buffers */
	int seed;
};

static const struct region regions[] = {
	{ "a page aligned buffer of 1 MB", 0, MB, 0, 0, 1 },
	{ "a buffer at offset 8 in a page", 2 * MB, 72 * KB, 8, 0, 2 },
	{ "a buffer at offset 2 in a page", 3 * MB, 24 * KB, 2, 0, 3 },
	{ "writev and readv with several buffers", 4 * MB, 0, 0, 1, 4 },
	{ "one transfer of 4 MB (several commands)", 8 * MB, 4 * MB, 0, 0, 5 },
	{ "the marker region", MARKER_OFFSET, MARKER_SIZE, 0, 0, MARKER_SEED },
};

/* The buffers of the vector region: size and offset in a page. */
static const struct { size_t size, misalign; } vec[] = {
	{ 4096, 0 }, { 512, 8 }, { 1536, 100 & ~3 }, { 8192, 0 },
	{ 2048, 2 }, { 512, 0 },
};
#define NVEC	(sizeof(vec) / sizeof(vec[0]))

static int failures;

static void
fail(const char *what, const char *detail)
{
	printf("FAIL: %s: %s\n", what, detail);
	failures++;
}

static unsigned char
pattern(off_t pos, int seed)
{
	return (unsigned char)((pos * 7 + (pos >> 9) * 13 + seed * 31) & 0xff);
}

static void
fill(unsigned char *buf, off_t pos, size_t size, int seed)
{
	size_t i;

	for (i = 0; i < size; i++)
		buf[i] = pattern(pos + (off_t)i, seed);
}

static int
check(const unsigned char *buf, off_t pos, size_t size, int seed)
{
	size_t i;

	for (i = 0; i < size; i++) {
		if (buf[i] != pattern(pos + (off_t)i, seed)) {
			printf("      byte at %lld: 0x%02x, expected 0x%02x\n",
			    (long long)(pos + (off_t)i), buf[i],
			    pattern(pos + (off_t)i, seed));
			return 0;
		}
	}
	return 1;
}

/* A buffer of 'size' bytes at offset 'misalign' in a page. */
static unsigned char *
get_buffer(size_t size, size_t misalign, void **base)
{
	if (posix_memalign(base, 4096, size + 4096) != 0) {
		perror("posix_memalign");
		exit(1);
	}
	return (unsigned char *)*base + misalign;
}

static void
do_vector(int fd, const struct region *r, int write_it)
{
	struct iovec iov[NVEC];
	void *base[NVEC];
	size_t i, total = 0;
	off_t pos = r->offset;
	ssize_t n;

	for (i = 0; i < NVEC; i++) {
		iov[i].iov_base = get_buffer(vec[i].size, vec[i].misalign,
		    &base[i]);
		iov[i].iov_len = vec[i].size;
		if (write_it)
			fill(iov[i].iov_base, pos + (off_t)total, vec[i].size,
			    r->seed);
		else
			memset(iov[i].iov_base, 0, vec[i].size);
		total += vec[i].size;
	}
	if (lseek(fd, pos, SEEK_SET) != pos) {
		fail(r->name, "lseek");
		return;
	}
	n = write_it ? writev(fd, iov, NVEC) : readv(fd, iov, NVEC);
	if (n != (ssize_t)total) {
		fail(r->name, write_it ? "writev" : "readv");
		return;
	}
	if (!write_it) {
		for (i = 0, total = 0; i < NVEC; i++) {
			if (!check(iov[i].iov_base, pos + (off_t)total,
			    vec[i].size, r->seed)) {
				fail(r->name, "the data read is not the data "
				    "written");
				break;
			}
			total += vec[i].size;
		}
	}
	for (i = 0; i < NVEC; i++)
		free(base[i]);
}

static void
do_region(int fd, const struct region *r, int write_it)
{
	unsigned char *buf;
	void *base;

	if (r->vector) {
		do_vector(fd, r, write_it);
		return;
	}
	buf = get_buffer(r->size, r->misalign, &base);
	if (write_it) {
		fill(buf, r->offset, r->size, r->seed);
		if (pwrite(fd, buf, r->size, r->offset) != (ssize_t)r->size)
			fail(r->name, strerror(errno));
	} else {
		memset(buf, 0, r->size);
		if (pread(fd, buf, r->size, r->offset) != (ssize_t)r->size)
			fail(r->name, strerror(errno));
		else if (!check(buf, r->offset, r->size, r->seed))
			fail(r->name, "the data read is not the data written");
	}
	free(base);
}

/* A read at the end of the device gives 0; across the end, a short count. */
static void
check_end(int fd)
{
	struct part_geom geom;
	unsigned char *buf;
	void *base;
	ssize_t n;

	if (ioctl(fd, DIOCGETP, &geom) != 0) {
		fail("the size of the device", strerror(errno));
		return;
	}
	buf = get_buffer(8192, 0, &base);
	n = pread(fd, buf, 4096, (off_t)geom.size);
	if (n != 0)
		fail("a read at the end of the device gives 0", "other count");
	n = pread(fd, buf, 8192, (off_t)geom.size - 4096);
	if (n != 4096)
		fail("a read across the end of the device gives the bytes "
		    "before the end", "other count");
	free(base);
	printf("ok: the device has %llu bytes\n",
	    (unsigned long long)geom.size);
}

int
main(int argc, char **argv)
{
	size_t i;
	int fd, write_it;

	if (argc != 3 || (strcmp(argv[2], "write") != 0 &&
	    strcmp(argv[2], "verify") != 0)) {
		fprintf(stderr, "usage: %s DEVICE write|verify\n", argv[0]);
		return 2;
	}
	write_it = strcmp(argv[2], "write") == 0;
	if ((fd = open(argv[1], write_it ? O_RDWR : O_RDONLY)) < 0) {
		perror(argv[1]);
		return 1;
	}

	for (i = 0; i < sizeof(regions) / sizeof(regions[0]); i++) {
		int before = failures;

		if (write_it)
			do_region(fd, &regions[i], 1);
		do_region(fd, &regions[i], 0);
		if (failures == before)
			printf("ok: %s\n", regions[i].name);
	}
	if (write_it) {
		check_end(fd);
		if (fsync(fd) != 0)
			fail("fsync", strerror(errno));
	}
	close(fd);
	return failures ? 1 : 0;
}
