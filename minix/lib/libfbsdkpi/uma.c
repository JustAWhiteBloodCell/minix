/*
 * UMA zones (uma(9)) of libfbsdkpi.
 *
 * A zone has no cache of items: an item comes from malloc(9) and goes back
 * to malloc(9), and each allocation calls the init and ctor functions of
 * the zone (each free calls dtor and fini). UMA can release items to the
 * system at any time, thus FreeBSD code must not expect that an item keeps
 * the state of its init function after a free. A cache zone
 * (uma_zcache_create()) gets its items from its import function and gives
 * them back with its release function.
 *
 * malloc(9) gives a block of at most one page at a multiple of a power of
 * two at least as large as the block. Thus an item that is at least as
 * large as its alignment is aligned.
 *
 * A zone with UMA_ZONE_SMR frees an item after the read sections that can
 * see the item (smr.c). A zone with UMA_ZONE_PCPU gives items with one
 * element, for the virtual CPU (machine/pcpu_aux.h).
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/kernel.h>
#include <sys/lock.h>
#include <sys/malloc.h>
#include <sys/mutex.h>
#include <sys/smr.h>

#include <vm/vm.h>
#include <vm/uma.h>

static MALLOC_DEFINE(M_UMA, "uma", "UMA zones");

struct uma_zone {
	const char	*uz_name;
	size_t		 uz_size;	/* the size of an item */
	size_t		 uz_asize;	/* the size of the allocation */
	uma_ctor	 uz_ctor;
	uma_dtor	 uz_dtor;
	uma_init	 uz_init;
	uma_fini	 uz_fini;
	uma_import	 uz_import;
	uma_release	 uz_release;
	void		*uz_arg;
	uint32_t	 uz_flags;
	struct mtx	 uz_lock;
	int		 uz_cur;	/* the number of allocated items */
	int		 uz_max;	/* the limit of uz_cur, or 0 */
	smr_t		 uz_smr;	/* of a zone with UMA_ZONE_SMR */
};

static unsigned int cache_align_mask = CACHE_LINE_SIZE - 1;

static uma_zone_t
zone_create(const char *name, size_t size, uma_ctor ctor, uma_dtor dtor,
    uma_init uminit, uma_fini fini, int align, uint32_t flags)
{
	uma_zone_t zone;

	if ((size_t)align >= PAGE_SIZE)
		panic("uma_zcreate: zone \"%s\": alignment %d", name,
		    align + 1);
	zone = malloc(sizeof(*zone), M_UMA, M_WAITOK | M_ZERO);
	zone->uz_name = name;
	zone->uz_size = size;
	zone->uz_asize = MAX(size, (size_t)align + 1);
	zone->uz_ctor = ctor;
	zone->uz_dtor = dtor;
	zone->uz_init = uminit;
	zone->uz_fini = fini;
	zone->uz_flags = flags;
	if (flags & UMA_ZONE_SMR)
		zone->uz_smr = smr_create(name, 0, 0);
	mtx_init(&zone->uz_lock, name, NULL, MTX_DEF);
	return (zone);
}

uma_zone_t
uma_zcreate(const char *name, size_t size, uma_ctor ctor, uma_dtor dtor,
    uma_init uminit, uma_fini fini, int align, uint32_t flags)
{

	return (zone_create(name, size, ctor, dtor, uminit, fini, align,
	    flags));
}

uma_zone_t
uma_zcache_create(const char *name, int size, uma_ctor ctor, uma_dtor dtor,
    uma_init zinit, uma_fini zfini, uma_import zimport, uma_release zrelease,
    void *arg, int flags)
{
	uma_zone_t zone;

	zone = zone_create(name, size < 0 ? 0 : size, ctor, dtor, zinit, zfini,
	    0, flags);
	zone->uz_import = zimport;
	zone->uz_release = zrelease;
	zone->uz_arg = arg;
	return (zone);
}

void
uma_zdestroy(uma_zone_t zone)
{

	if (zone->uz_cur != 0)
		printf("uma_zdestroy: zone \"%s\" has %d items\n",
		    zone->uz_name, zone->uz_cur);
	if (zone->uz_flags & UMA_ZONE_SMR)
		smr_destroy(zone->uz_smr);
	mtx_destroy(&zone->uz_lock);
	free(zone, M_UMA);
}

/* Count an item; with M_WAITOK, wait while the zone is at its limit. */
static int
zone_take(uma_zone_t zone, int flags)
{

	mtx_lock(&zone->uz_lock);
	while (zone->uz_max != 0 && zone->uz_cur >= zone->uz_max) {
		if (flags & M_NOWAIT) {
			mtx_unlock(&zone->uz_lock);
			return (0);
		}
		msleep(zone, &zone->uz_lock, 0, "zonelimit", 0);
	}
	zone->uz_cur++;
	mtx_unlock(&zone->uz_lock);
	return (1);
}

static void
zone_put(uma_zone_t zone)
{

	mtx_lock(&zone->uz_lock);
	zone->uz_cur--;
	if (zone->uz_max != 0)
		wakeup_one(zone);
	mtx_unlock(&zone->uz_lock);
}

static void
item_release(uma_zone_t zone, void *item)
{

	if (zone->uz_fini != NULL)
		zone->uz_fini(item, zone->uz_size);
	if (zone->uz_import != NULL)
		zone->uz_release(zone->uz_arg, &item, 1);
	else
		free(item, M_UMA);
}

void *
uma_zalloc_arg(uma_zone_t zone, void *udata, int flags)
{
	void *item;

	if (!zone_take(zone, flags))
		return (NULL);
	if (zone->uz_import != NULL) {
		if (zone->uz_import(zone->uz_arg, &item, 1, -1,
		    flags & ~M_ZERO) != 1)
			goto fail;
	} else {
		item = malloc(zone->uz_asize, M_UMA, (flags & ~M_ZERO) |
		    ((zone->uz_flags & UMA_ZONE_ZINIT) ? M_ZERO : 0));
		if (item == NULL)
			goto fail;
	}
	if (zone->uz_init != NULL &&
	    zone->uz_init(item, zone->uz_size, flags) != 0) {
		if (zone->uz_import != NULL)
			zone->uz_release(zone->uz_arg, &item, 1);
		else
			free(item, M_UMA);
		goto fail;
	}
	if (zone->uz_ctor != NULL &&
	    zone->uz_ctor(item, zone->uz_size, udata, flags) != 0) {
		item_release(zone, item);
		goto fail;
	}
	if (flags & M_ZERO)
		bzero(item, zone->uz_size);
	return (item);
fail:
	zone_put(zone);
	return (NULL);
}

void *
uma_zalloc_domain(uma_zone_t zone, void *udata, int domain __unused,
    int flags)
{

	return (uma_zalloc_arg(zone, udata, flags));
}

void
uma_zfree_arg(uma_zone_t zone, void *item, void *udata)
{

	if (item == NULL)
		return;
	if (zone->uz_dtor != NULL)
		zone->uz_dtor(item, zone->uz_size, udata);
	item_release(zone, item);
	zone_put(zone);
}

/*
 * Zones with safe memory reclamation. uma_zone_set_smr() gives a zone the
 * SMR context of a different zone.
 */
void
uma_zone_set_smr(uma_zone_t zone, smr_t smr)
{

	zone->uz_smr = smr;
}

smr_t
uma_zone_get_smr(uma_zone_t zone)
{

	return (zone->uz_smr);
}

void *
uma_zalloc_smr(uma_zone_t zone, int flags)
{

	return (uma_zalloc_arg(zone, NULL, flags));
}

void
uma_zfree_smr(uma_zone_t zone, void *item)
{

	if (item == NULL)
		return;
	smr_synchronize(zone->uz_smr);
	uma_zfree_arg(zone, item, NULL);
}

/* Per-CPU zones: the zones that FreeBSD code uses, by the item size. */
uma_zone_t pcpu_zone_4, pcpu_zone_8, pcpu_zone_16, pcpu_zone_32, pcpu_zone_64;

static void
pcpu_zones_init(void *arg __unused)
{

	pcpu_zone_4 = zone_create("pcpu-4", 4, NULL, NULL, NULL, NULL,
	    UMA_ALIGN_PTR, UMA_ZONE_PCPU);
	pcpu_zone_8 = zone_create("pcpu-8", 8, NULL, NULL, NULL, NULL,
	    UMA_ALIGN_PTR, UMA_ZONE_PCPU);
	pcpu_zone_16 = zone_create("pcpu-16", 16, NULL, NULL, NULL, NULL,
	    UMA_ALIGN_PTR, UMA_ZONE_PCPU);
	pcpu_zone_32 = zone_create("pcpu-32", 32, NULL, NULL, NULL, NULL,
	    UMA_ALIGN_PTR, UMA_ZONE_PCPU);
	pcpu_zone_64 = zone_create("pcpu-64", 64, NULL, NULL, NULL, NULL,
	    UMA_ALIGN_PTR, UMA_ZONE_PCPU);
}
SYSINIT(pcpu_zones, SI_SUB_COUNTER, SI_ORDER_FIRST, pcpu_zones_init, NULL);

void *
uma_zalloc_pcpu_arg(uma_zone_t zone, void *udata, int flags)
{

	return (uma_zalloc_arg(zone, udata, flags));
}

void
uma_zfree_pcpu_arg(uma_zone_t zone, void *item, void *udata)
{

	uma_zfree_arg(zone, item, udata);
}

/* The zones have no reserve: the memory of the process is the limit. */
void
uma_zone_reserve(uma_zone_t zone __unused, int nitems __unused)
{
}

int
uma_zone_reserve_kva(uma_zone_t zone __unused, int nitems __unused)
{

	return (1);
}

void
uma_prealloc(uma_zone_t zone __unused, int itemcnt __unused)
{
}

int
uma_zone_set_max(uma_zone_t zone, int nitems)
{

	mtx_lock(&zone->uz_lock);
	zone->uz_max = nitems;
	wakeup(zone);
	mtx_unlock(&zone->uz_lock);
	return (nitems);
}

int
uma_zone_get_max(uma_zone_t zone)
{

	return (zone->uz_max);
}

int
uma_zone_get_cur(uma_zone_t zone)
{

	return (zone->uz_cur);
}

int
uma_zone_exhausted(uma_zone_t zone)
{

	return (zone->uz_max != 0 && zone->uz_cur >= zone->uz_max);
}

void
uma_zone_set_maxcache(uma_zone_t zone __unused, int nitems __unused)
{
}

void
uma_zone_set_warning(uma_zone_t zone __unused, const char *warning __unused)
{
}

void
uma_zone_set_maxaction(uma_zone_t zone __unused, uma_maxaction_t f __unused)
{
}

void
uma_zone_set_init(uma_zone_t zone, uma_init uminit)
{

	zone->uz_init = uminit;
}

void
uma_zone_set_fini(uma_zone_t zone, uma_fini fini)
{

	zone->uz_fini = fini;
}

void
uma_zwait(uma_zone_t zone __unused)
{
}

void
uma_zone_reclaim(uma_zone_t zone __unused, int req __unused)
{
}

void
uma_reclaim(int req __unused)
{
}

unsigned int
uma_get_cache_align_mask(void)
{

	return (cache_align_mask);
}

void
uma_set_cache_align_mask(unsigned int mask)
{

	cache_align_mask = mask;
}
