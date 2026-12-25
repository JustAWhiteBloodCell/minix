/*
 * libfbsdvfs, the host part: the memory and the disk (fbsdvfs_host.h).
 */
#include <minix/drivers.h>
#include <minix/bdev.h>
#include <minix/fsdriver.h>
#include <minix/partition.h>
#include <minix/vm.h>
#include <sys/dkio.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <pthread.h>
#include <sha2.h>
#include <stdlib.h>
#include <string.h>

#include "fbsdvfs_host.h"
#include "service.h"

/* The sector size of a disk whose driver does not tell it. */
#define SECTOR_SIZE_DEFAULT	512

static dev_t disk_dev = NO_DEV;
static int disk_writable;

/*
 * libbdev has one lock: it protects the grants and the tables of the
 * library. bdev_set_lock() makes the library release it while a request is
 * at the driver, thus the threads do I/O at the same time.
 */
static pthread_mutex_t bdev_mtx = PTHREAD_MUTEX_INITIALIZER;

static void
bdev_lock(void)
{

	pthread_mutex_lock(&bdev_mtx);
}

static void
bdev_unlock(void)
{

	pthread_mutex_unlock(&bdev_mtx);
}

void
service_disk_init(void)
{

	bdev_set_lock(bdev_lock, bdev_unlock);
}

int
service_disk_open(dev_t dev, int writable)
{
	int r;

	r = bdev_open(dev, writable ? BDEV_R_BIT | BDEV_W_BIT : BDEV_R_BIT);
	if (r != OK)
		return r;
	disk_dev = dev;
	disk_writable = writable;
	return OK;
}

void
service_disk_close(void)
{

	(void)bdev_close(disk_dev);
	disk_dev = NO_DEV;
}

void *
fbsdvfs_host_pages_alloc(unsigned long size)
{
	void *p;

	p = mmap(NULL, size, PROT_READ | PROT_WRITE,
	    MAP_ANON | MAP_PRIVATE | MAP_PREALLOC, -1, 0);
	return p == MAP_FAILED ? NULL : p;
}

void
fbsdvfs_host_pages_free(void *ptr, unsigned long size)
{

	(void)munmap(ptr, size);
}

unsigned long
fbsdvfs_host_mem_pages(void)
{
	struct vm_stats_info vsi;

	if (vm_info_stats(&vsi) != OK)
		return 0;
	return vsi.vsi_total;
}

/*
 * VM keeps a reserve of 1/64 of the memory, from 1 MB to 16 MB, for the page
 * faults of system processes (minix/servers/vm/alloc.c). A system process
 * such as this server can use the reserve, but the buffer cache must not:
 * the cache keeps free the reserve and the same amount again.
 *
 * The cache asks for each new block of memory. A request to VM for each
 * block took more time than the write of the block, thus the answer of VM
 * gives a budget: a quarter of the free memory above the limit. The cache
 * asks VM again when it has used the budget, or after MEM_ASK_TICKS, because
 * other processes also use memory.
 */
#define MEM_ASK_TICKS	(sys_hz() / 10)

static pthread_mutex_t mem_mtx = PTHREAD_MUTEX_INITIALIZER;
static unsigned long mem_budget;	/* bytes before the next request */
static clock_t mem_asked;		/* the time of the last request */

int
fbsdvfs_host_mem_low(unsigned long size)
{
	struct vm_stats_info vsi;
	unsigned long reserve, limit;
	clock_t now = getticks();
	int low;

	pthread_mutex_lock(&mem_mtx);
	if (size <= mem_budget && now - mem_asked < MEM_ASK_TICKS) {
		mem_budget -= size;
		pthread_mutex_unlock(&mem_mtx);
		return 0;
	}
	mem_budget = 0;
	if (vm_info_stats(&vsi) != OK) {
		pthread_mutex_unlock(&mem_mtx);
		return 0;
	}
	mem_asked = now;
	reserve = vsi.vsi_total / 64;
	if (reserve < 256)
		reserve = 256;
	if (reserve > 4096)
		reserve = 4096;
	limit = 2 * reserve + size / vsi.vsi_pagesize;
	low = vsi.vsi_free < limit;
	if (!low)
		mem_budget = (vsi.vsi_free - limit) / 4 * vsi.vsi_pagesize;
	pthread_mutex_unlock(&mem_mtx);
	return low;
}

/*
 * Random numbers: SHA-256 of a secret key and a counter. arc4random(3) opens
 * /dev/urandom in each new thread, and VFS cannot do that for the server
 * while it waits for a reply to a mount request. Thus the server gets the
 * key from it before the first request.
 */
static pthread_mutex_t random_lock = PTHREAD_MUTEX_INITIALIZER;
static struct {
	unsigned char	key[32];
	uint64_t	counter;
} random_state;

void
service_random_init(void)
{

	arc4random_buf(random_state.key, sizeof(random_state.key));
}

void
fbsdvfs_host_random(void *ptr, unsigned long len)
{
	unsigned char hash[SHA256_DIGEST_LENGTH];
	SHA256_CTX ctx;
	char *p = ptr;
	size_t n;

	for (; len > 0; p += n, len -= n) {
		SHA256_Init(&ctx);
		pthread_mutex_lock(&random_lock);
		random_state.counter++;
		SHA256_Update(&ctx, (const void *)&random_state,
		    sizeof(random_state));
		pthread_mutex_unlock(&random_lock);
		SHA256_Final(hash, &ctx);
		n = MIN(len, sizeof(hash));
		memcpy(p, hash, n);
	}
}

int
fbsdvfs_host_disk_info(unsigned long long *size, unsigned int *secsize)
{
	off_t media;
	u_int sector;
	int r;

	if ((r = bdev_ioctl(disk_dev, DIOCGMEDIASIZE, &media, NONE)) != OK)
		return service_errno(r);
	if (bdev_ioctl(disk_dev, DIOCGSECTORSIZE, &sector, NONE) != OK)
		sector = SECTOR_SIZE_DEFAULT;
	*size = media;
	*secsize = sector;
	return 0;
}

int
fbsdvfs_host_disk_writable(void)
{

	return disk_writable;
}

/*
 * A driver can transfer less than the request, for example at the limit of
 * its hardware: do the rest with more requests.
 */
long
fbsdvfs_host_disk_rw(int write, long long off, const struct fbsdvfs_iov *iov,
    int cnt, int *error)
{
	iovec_t vec[FBSDVFS_IOV_MAX];
	size_t skip = 0;	/* the bytes of iov[first] that are done */
	long done = 0;
	ssize_t r;
	int first = 0, i, n;

	*error = 0;
	while (first < cnt) {
		for (i = first, n = 0; i < cnt; i++, n++) {
			vec[n].iov_addr = (vir_bytes)iov[i].base;
			vec[n].iov_size = iov[i].len;
		}
		vec[0].iov_addr += skip;
		vec[0].iov_size -= skip;
		if (n == 1 && write)
			r = bdev_write(disk_dev, off + done,
			    (char *)vec[0].iov_addr, vec[0].iov_size,
			    BDEV_NOFLAGS);
		else if (n == 1)
			r = bdev_read(disk_dev, off + done,
			    (char *)vec[0].iov_addr, vec[0].iov_size,
			    BDEV_NOFLAGS);
		else if (write)
			r = bdev_scatter(disk_dev, off + done, vec, n,
			    BDEV_NOFLAGS);
		else
			r = bdev_gather(disk_dev, off + done, vec, n,
			    BDEV_NOFLAGS);
		if (r <= 0) {
			/* 0 is the end of the disk. */
			*error = r == 0 ? -(EIO) : service_errno(r);
			break;
		}
		done += r;
		skip += r;
		while (first < cnt && skip >= iov[first].len)
			skip -= iov[first++].len;
	}
	return done;
}

/* The block drivers have no request that writes the cache of the disk. */
int
fbsdvfs_host_disk_flush(void)
{

	return 0;
}

int
fbsdvfs_host_copy(void *cookie, unsigned long off, void *buf,
    unsigned long len, int to_user)
{
	const struct fsdriver_data *data = cookie;
	int r;

	r = to_user ? fsdriver_copyout(data, off, buf, len) :
	    fsdriver_copyin(data, off, buf, len);
	return r == OK ? 0 : -(EFAULT);
}

/*
 * The raw access to the mounted disk, for the requests of the block device.
 * The requests can start and end in a sector; the driver takes only
 * complete sectors.
 */
#define RAW_CHUNK	65536

ssize_t
service_disk_raw(struct fsdriver_data *data, size_t bytes, off_t pos,
    int write)
{
	unsigned long long size;
	unsigned int sec, head;
	struct fbsdvfs_iov iov;
	size_t done = 0, len;
	char *buf;
	int error, r = OK;

	if ((error = fbsdvfs_host_disk_info(&size, &sec)) != 0)
		return -(error);
	if (write && !disk_writable)
		return EROFS;
	if ((unsigned long long)pos >= size)
		return 0;
	if (bytes > size - pos)
		bytes = size - pos;
	if ((buf = malloc(RAW_CHUNK)) == NULL)
		return ENOMEM;
	while (done < bytes) {
		head = (pos + done) % sec;
		len = MIN(bytes - done, RAW_CHUNK - head);
		iov.base = buf;
		iov.len = roundup(head + len, sec);
		error = 0;
		if (!write || head != 0 || len % sec != 0)
			(void)fbsdvfs_host_disk_rw(0, pos + done - head, &iov,
			    1, &error);
		if (error == 0 && write) {
			if ((r = fsdriver_copyin(data, done, buf + head,
			    len)) != OK)
				break;
			(void)fbsdvfs_host_disk_rw(1, pos + done - head, &iov,
			    1, &error);
		}
		if (error != 0) {
			r = service_error(error);
			break;
		}
		if (!write && (r = fsdriver_copyout(data, done, buf + head,
		    len)) != OK)
			break;
		done += len;
	}
	free(buf);
	return done > 0 ? (ssize_t)done : r;
}

/*
 * The raw access to a block device that is not the disk of this server. VFS
 * sends the requests of all block devices that no file system has mounted to
 * the server of the root file system (minix/servers/vfs/open.c), for example
 * dd(1) or newfs(8) on a different disk. VFS opened the device, and gave the
 * label of its driver with REQ_NEWDRIVER (bdev_driver()).
 */
ssize_t
service_dev_raw(dev_t dev, struct fsdriver_data *data, size_t bytes,
    off_t pos, int write)
{
	struct part_geom part;
	u_int sec;
	size_t done = 0, len, head, span;
	ssize_t n;
	char *buf;
	int r = OK;

	if (pos < 0)
		return EINVAL;
	if ((r = bdev_ioctl(dev, DIOCGETP, &part, NONE)) != OK)
		return r;
	if (bdev_ioctl(dev, DIOCGSECTORSIZE, &sec, NONE) != OK || sec == 0 ||
	    RAW_CHUNK % sec != 0)
		sec = SECTOR_SIZE_DEFAULT;
	if ((uint64_t)pos >= part.size)
		return 0;
	if (bytes > part.size - pos)
		bytes = part.size - pos;
	if ((buf = malloc(RAW_CHUNK)) == NULL)
		return ENOMEM;
	while (done < bytes) {
		head = (pos + done) % sec;
		len = MIN(bytes - done, RAW_CHUNK - head);
		span = roundup(head + len, sec);
		/* A part of a sector: read the sector first. */
		if (!write || head != 0 || len % sec != 0) {
			n = bdev_read(dev, pos + done - head, buf, span,
			    BDEV_NOFLAGS);
			if (n < 0) {
				r = n;
				break;
			}
			if ((size_t)n < span)
				memset(buf + n, 0, span - n);
		}
		if (write) {
			if ((r = fsdriver_copyin(data, done, buf + head,
			    len)) != OK)
				break;
			n = bdev_write(dev, pos + done - head, buf, span,
			    BDEV_NOFLAGS);
			if (n < 0) {
				r = n;
				break;
			}
		} else if ((r = fsdriver_copyout(data, done, buf + head,
		    len)) != OK)
			break;
		done += len;
	}
	free(buf);
	return done > 0 ? (ssize_t)done : r;
}
