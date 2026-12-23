/*
 * libfbsdvfs, the host part: the pages of files in the cache of VM.
 *
 * VM maps files with the pages of its own cache. It asks for a page with a
 * peek request, and tells with a poke request that a process writes, or
 * wrote, to a page of a shared mapping. The buffers of the file system
 * (bio.c) have other memory than the cache of VM. This file keeps the two
 * the same:
 *
 * - A peek reads the page from the file system and gives it to VM.
 * - A write request also changes the pages that VM has.
 * - A poke writes the page to the file system. VM does not tell when a
 *   process stops writing, thus the page stays "poked": a read request and a
 *   sync examine the poked pages first, and write the pages that changed.
 * - A truncation clears or removes the pages.
 *
 * A page also has the generation number of its file. The file system can
 * give the number of a removed file to a new file. A new regular file
 * removes the pages of the number (mapcache_forget()), but a directory, a
 * device or a symbolic link does not: a page with a different generation is
 * of a file that is gone, and it is never written.
 *
 * VM finds a page by the number of the file and the offset in it. Each page
 * also needs a place on the disk. The pages here are not blocks of the disk,
 * thus they get places after the end of all disks, and each place is used one
 * time only.
 *
 * VM can remove a page from its cache when no process has it mapped. The
 * server maps only the last MAPPED_MAX pages that it used, and maps the other
 * pages again when it needs them (vm_map_cacheblock()): if VM does not have
 * the page, the page is gone.
 *
 * The locks: each file has one of STRIPES locks, by its number. The lock
 * protects the pages of the file, and it is held during the requests that
 * change the data of the file. 'lru_lock' comes after it. A thread that has
 * the lock of a file only tries to take the lock of another one.
 */
#include <minix/drivers.h>
#include <minix/fsdriver.h>
#include <minix/vfsif.h>
#include <minix/vm.h>
#include <sys/mman.h>
#include <sys/queue.h>
#include <machine/param.h>
#include <machine/vmparam.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#include "fbsdvfs_host.h"
#include "service.h"

#define STRIPES		256		/* powers of 2 */
#define HASH_SIZE	16384
#define MAPPED_MAX	4096
#define CLUSTER		(16 * PAGE_SIZE)	/* the data of one peek */
#define PLACE_FIRST	((off_t)1 << 60)

struct mpage {
	LIST_ENTRY(mpage)	hash;
	TAILQ_ENTRY(mpage)	lru;	/* if 'va' is not NULL */
	ino_t			ino;
	unsigned int		gen;	/* the generation of the file */
	off_t			off;
	off_t			place;	/* the offset on the disk for VM */
	char			*va;	/* the mapping of the server */
	int			poked;
};
LIST_HEAD(mpage_list, mpage);

static struct stripe {
	pthread_mutex_t		lock;
	volatile int		pages;
	volatile int		poked;
	struct mpage_list	hash[HASH_SIZE / STRIPES];
} stripes[STRIPES];

static pthread_mutex_t lru_lock = PTHREAD_MUTEX_INITIALIZER;
static TAILQ_HEAD(, mpage) lru = TAILQ_HEAD_INITIALIZER(lru);
static int nmapped;
static off_t next_place = PLACE_FIRST;	/* with lru_lock */

static dev_t map_devs[FBSDVFS_MOUNTS];	/* the device of each mount */
static u32_t vm_flags;			/* VM does not use the flags */

static dev_t
map_dev(ino_t ino)
{

	return map_devs[FS_INO_MOUNT(ino)];
}

static struct stripe *
stripe_of(ino_t ino)
{

	return &stripes[ino & (STRIPES - 1)];
}

static struct mpage_list *
bucket(struct stripe *s, ino_t ino, off_t off)
{

	return &s->hash[(ino / STRIPES + off / PAGE_SIZE) %
	    (HASH_SIZE / STRIPES)];
}

static struct mpage *
page_find(struct stripe *s, ino_t ino, off_t off)
{
	struct mpage *p;

	LIST_FOREACH(p, bucket(s, ino, off), hash)
		if (p->ino == ino && p->off == off)
			return p;
	return NULL;
}

static void
page_unmap(struct mpage *p)
{

	if (p->va == NULL)
		return;
	(void)munmap(p->va, PAGE_SIZE);
	p->va = NULL;
	pthread_mutex_lock(&lru_lock);
	TAILQ_REMOVE(&lru, p, lru);
	nmapped--;
	pthread_mutex_unlock(&lru_lock);
}

/* Put a mapped page in the list. Unmap old pages if there are too many. */
static void
page_mapped(struct stripe *s, struct mpage *p, char *va)
{
	struct mpage *old, *next;
	struct stripe *os;
	char *old_va;

	p->va = va;
	pthread_mutex_lock(&lru_lock);
	TAILQ_INSERT_TAIL(&lru, p, lru);
	nmapped++;
	for (old = TAILQ_FIRST(&lru); nmapped > MAPPED_MAX && old != NULL;
	    old = next) {
		next = TAILQ_NEXT(old, lru);
		os = stripe_of(old->ino);
		/* The caller can use the other pages of its own file. */
		if (os == s || pthread_mutex_trylock(&os->lock) != 0)
			continue;
		old_va = old->va;
		old->va = NULL;
		TAILQ_REMOVE(&lru, old, lru);
		nmapped--;
		pthread_mutex_unlock(&os->lock);
		(void)munmap(old_va, PAGE_SIZE);
	}
	pthread_mutex_unlock(&lru_lock);
}

static void
page_free(struct stripe *s, struct mpage *p)
{

	page_unmap(p);
	LIST_REMOVE(p, hash);
	s->pages--;
	s->poked -= p->poked;
	free(p);
}

/*
 * Map a page of the cache of VM. If VM does not have it, free the page and
 * give NULL.
 */
static char *
page_map(struct stripe *s, struct mpage *p)
{
	void *va;

	if (p->va != NULL)
		return p->va;
	va = vm_map_cacheblock(map_dev(p->ino), p->place, p->ino, p->off, &vm_flags,
	    PAGE_SIZE);
	if (va == MAP_FAILED) {
		page_free(s, p);
		return NULL;
	}
	page_mapped(s, p, va);
	return p->va;
}

/* Read or write a part of a file with memory of the server. */
static long
file_read(ino_t ino, char *buf, size_t len, off_t off)
{
	struct fsdriver_data data;

	data.endpt = SELF;
	data.ptr = buf;
	data.size = len;
	return fbsdvfs_read(ino, &data, len, off);
}

static long
file_write(ino_t ino, char *buf, size_t len, off_t off)
{
	struct fsdriver_data data;

	data.endpt = SELF;
	data.ptr = buf;
	data.size = len;
	return fbsdvfs_write(ino, &data, len, off);
}

/* Remove a page from the table and from the cache of VM. */
static void
page_forget(struct stripe *s, struct mpage *p)
{

	(void)vm_forget_cacheblock(map_dev(p->ino), p->place, PAGE_SIZE);
	page_free(s, p);
}

/*
 * Write a poked page to the file system. With 'force', write it also if it
 * did not change: the write gives a page in a hole its blocks. The part after
 * the end of the file is not written: the size does not change. 'size' and
 * 'gen' are of the file that has the number of the page now: if 'gen' is not
 * the generation of the page, the page is of a removed file and it goes.
 */
static int
page_flush(struct stripe *s, struct mpage *p, off_t size, unsigned int gen,
    int force)
{
	char buf[PAGE_SIZE] __aligned(8);
	ino_t ino = p->ino;
	off_t off = p->off;
	size_t len;
	long r;

	if (p->gen != gen) {
		page_forget(s, p);
		return OK;
	}
	if (off >= size || page_map(s, p) == NULL)
		return OK;
	len = MIN(size - off, PAGE_SIZE);
	if (!force) {
		r = file_read(ino, buf, len, off);
		if (r == (long)len && memcmp(buf, p->va, len) == 0)
			return OK;
	}
	r = file_write(ino, p->va, len, off);
	return r < 0 ? service_error((int)-r) : OK;
}

/* Get the size and the generation of the file that has the number 'ino'. */
static int
file_size(ino_t ino, off_t *size, unsigned int *gen)
{
	struct fbsdvfs_attr attr;
	int error;

	if ((error = fbsdvfs_getattr(ino, &attr)) != 0)
		return service_error(error);
	*size = attr.size;
	*gen = attr.gen;
	return OK;
}

/* Write the poked pages of a part of a file that changed. */
static void
flush_range(struct stripe *s, ino_t ino, off_t off, size_t len)
{
	struct mpage *p;
	off_t pos, size;
	unsigned int gen;

	if (s->poked == 0 || file_size(ino, &size, &gen) != OK)
		return;
	for (pos = off - off % PAGE_SIZE; pos < MIN(off + (off_t)len, size);
	    pos += PAGE_SIZE)
		if ((p = page_find(s, ino, pos)) != NULL && p->poked)
			(void)page_flush(s, p, size, gen, FALSE);
}

/*
 * Give VM the pages of a part of a file. VM can have some of them. A page
 * that VM asks for and that is in the table is gone from VM, or a different
 * request brought it.
 */
static int
fill(struct stripe *s, ino_t ino, unsigned int gen, off_t start, off_t end)
{
	struct mpage *p;
	off_t pos, place;
	size_t len, i;
	char *buf;
	long r;

	for (pos = start; pos < end; pos += len) {
		len = PAGE_SIZE;
		if ((p = page_find(s, ino, pos)) != NULL &&
		    page_map(s, p) != NULL)
			continue;
		while (pos + (off_t)len < end &&
		    page_find(s, ino, pos + len) == NULL)
			len += PAGE_SIZE;

		buf = mmap(NULL, len, PROT_READ | PROT_WRITE,
		    MAP_ANON | MAP_PRIVATE, -1, 0);
		if (buf == MAP_FAILED)
			return ENOMEM;
		if ((r = file_read(ino, buf, len, pos)) < 0) {
			(void)munmap(buf, len);
			return service_error((int)-r);
		}
		/* VM takes only pages that have memory: write to all. */
		memset(buf + r, 0, len - r);
		pthread_mutex_lock(&lru_lock);
		place = next_place;
		next_place += len;
		pthread_mutex_unlock(&lru_lock);
		r = vm_set_cacheblock(buf, map_dev(ino), place, ino, pos,
		    &vm_flags, len, 0);
		if (r != OK) {
			(void)munmap(buf, len);
			return (int)r;
		}
		for (i = 0; i < len; i += PAGE_SIZE) {
			if ((p = calloc(1, sizeof(*p))) == NULL)
				panic("fbsdvfs: no memory for a page");
			p->ino = ino;
			p->gen = gen;
			p->off = pos + i;
			p->place = place + i;
			LIST_INSERT_HEAD(bucket(s, ino, p->off), p, hash);
			s->pages++;
			page_mapped(s, p, buf + i);
		}
	}
	return OK;
}

/*
 * The requests.
 */
void
mapcache_init(void)
{
	int i, j;

	for (i = 0; i < STRIPES; i++) {
		pthread_mutex_init(&stripes[i].lock, NULL);
		for (j = 0; j < HASH_SIZE / STRIPES; j++)
			LIST_INIT(&stripes[i].hash[j]);
	}
}

void
mapcache_mount(unsigned int mnt, dev_t dev)
{

	map_devs[mnt] = dev;
	/* The pages of an earlier mount of the disk. */
	(void)vm_clear_cache(dev);
}

void
mapcache_unmount(unsigned int mnt)
{
	struct mpage *p, *next;
	struct stripe *s;
	int i;

	for (s = stripes; s < &stripes[STRIPES]; s++) {
		pthread_mutex_lock(&s->lock);
		for (i = 0; s->pages > 0 && i < HASH_SIZE / STRIPES; i++)
			LIST_FOREACH_SAFE(p, &s->hash[i], hash, next)
				if (FS_INO_MOUNT(p->ino) == mnt)
					page_free(s, p);
		pthread_mutex_unlock(&s->lock);
	}
	(void)vm_clear_cache(map_devs[mnt]);
}

ssize_t
mapcache_peek(ino_t ino, size_t bytes, off_t pos)
{
	struct stripe *s = stripe_of(ino);
	off_t size, start, end;
	unsigned int gen;
	int r;

	pthread_mutex_lock(&s->lock);
	if ((r = file_size(ino, &size, &gen)) == OK && pos < size) {
		/* Read ahead: VM asks for one page at a time. */
		start = pos - pos % CLUSTER;
		end = roundup(MIN(pos + (off_t)bytes, size), CLUSTER);
		end = MIN(end, roundup(size, PAGE_SIZE));
		r = fill(s, ino, gen, start, end);
	} else if (r == OK)
		bytes = 0;		/* after the end of the file */
	pthread_mutex_unlock(&s->lock);
	return r == OK ? (ssize_t)bytes : r;
}

ssize_t
mapcache_poke(ino_t ino, size_t bytes, off_t pos)
{
	struct stripe *s = stripe_of(ino);
	struct mpage *p;
	off_t off, end, size;
	unsigned int gen;
	int r;

	pthread_mutex_lock(&s->lock);
	if ((r = file_size(ino, &size, &gen)) == OK && pos < size) {
		off = pos - pos % PAGE_SIZE;
		end = roundup(MIN(pos + (off_t)bytes, size), PAGE_SIZE);
		r = fill(s, ino, gen, off, end);
		for (; r == OK && off < end; off += PAGE_SIZE) {
			if ((p = page_find(s, ino, off)) == NULL)
				continue;
			if (!p->poked) {
				p->poked = 1;
				s->poked++;
				r = page_flush(s, p, size, gen, TRUE);
			} else
				r = page_flush(s, p, size, gen, FALSE);
		}
	} else if (r == OK)
		bytes = 0;
	pthread_mutex_unlock(&s->lock);
	return r == OK ? (ssize_t)bytes : r;
}

/* Before a read request: the processes can have changed mapped pages. */
void
mapcache_read(ino_t ino, off_t pos, size_t bytes)
{
	struct stripe *s = stripe_of(ino);

	if (s->poked == 0)
		return;
	pthread_mutex_lock(&s->lock);
	flush_range(s, ino, pos, bytes);
	pthread_mutex_unlock(&s->lock);
}

/* Write, and change the pages that VM has. */
long
mapcache_write(ino_t ino, struct fsdriver_data *data, size_t bytes, off_t pos)
{
	struct stripe *s = stripe_of(ino);
	struct mpage *p;
	off_t off, end;
	size_t len;
	long r;

	pthread_mutex_lock(&s->lock);
	r = fbsdvfs_write(ino, data, bytes, pos);
	if (r > 0 && s->pages > 0) {
		end = pos + r;
		for (off = pos; off < end; off += len) {
			len = MIN(PAGE_SIZE - off % PAGE_SIZE, end - off);
			p = page_find(s, ino, off - off % PAGE_SIZE);
			if (p != NULL && page_map(s, p) != NULL)
				(void)file_read(ino, p->va + off % PAGE_SIZE,
				    len, off);
		}
	}
	pthread_mutex_unlock(&s->lock);
	return r;
}

/*
 * Set the size of a file ('end' is 0), or clear a part of it.
 */
int
mapcache_trunc(ino_t ino, off_t start, off_t end)
{
	struct stripe *s = stripe_of(ino);
	struct mpage *p, *next;
	off_t from, to;
	int error, i;

	pthread_mutex_lock(&s->lock);
	error = end == 0 ? fbsdvfs_truncate(ino, start) :
	    fbsdvfs_zero(ino, start, end);
	for (i = 0; error == 0 && s->pages > 0 && i < HASH_SIZE / STRIPES;
	    i++)
		LIST_FOREACH_SAFE(p, &s->hash[i], hash, next) {
			if (p->ino != ino || p->off + PAGE_SIZE <= start ||
			    (end != 0 && p->off >= end))
				continue;
			if (end == 0 && p->off >= start) {
				page_forget(s, p);
				continue;
			}
			from = MAX(start - p->off, 0);
			to = end == 0 ? PAGE_SIZE :
			    MIN(end - p->off, PAGE_SIZE);
			if (page_map(s, p) != NULL)
				memset(p->va + from, 0, to - from);
		}
	pthread_mutex_unlock(&s->lock);
	return service_error(error);
}

/* A new file has the number of a file that is gone: remove its pages. */
void
mapcache_forget(ino_t ino)
{
	struct stripe *s = stripe_of(ino);
	struct mpage *p, *next;
	int i;

	if (s->pages == 0)
		return;
	pthread_mutex_lock(&s->lock);
	for (i = 0; i < HASH_SIZE / STRIPES; i++)
		LIST_FOREACH_SAFE(p, &s->hash[i], hash, next)
			if (p->ino == ino)
				page_forget(s, p);
	pthread_mutex_unlock(&s->lock);
}

/*
 * Before a sync: write all the poked pages of a mount that changed. A page
 * can be of a file that is gone: VM can have its pages until a new regular
 * file has its number. file_size() then gives an error, or a different
 * generation.
 */
void
mapcache_sync(unsigned int mnt)
{
	struct stripe *s;
	struct mpage *p, *next;
	off_t size;
	unsigned int gen;
	int i;

	for (s = stripes; s < &stripes[STRIPES]; s++) {
		if (s->poked == 0)
			continue;
		pthread_mutex_lock(&s->lock);
		for (i = 0; i < HASH_SIZE / STRIPES; i++)
			LIST_FOREACH_SAFE(p, &s->hash[i], hash, next)
				if (p->poked && FS_INO_MOUNT(p->ino) == mnt &&
				    file_size(p->ino, &size, &gen) == OK)
					(void)page_flush(s, p, size, gen,
					    FALSE);
		pthread_mutex_unlock(&s->lock);
	}
}
