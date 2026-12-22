/*
 * The statistics of ZFS (sys/kstat.h).
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/kernel.h>
#include <sys/malloc.h>
#include <sys/kstat.h>

static MALLOC_DEFINE(M_KSTAT, "kstat_data", "Kernel statistics");

/* The size of 'ndata' records of a type. */
static size_t
data_size(int type, unsigned int ndata)
{

	switch (type) {
	case KSTAT_TYPE_RAW:	return ndata;
	case KSTAT_TYPE_NAMED:	return ndata * sizeof(kstat_named_t);
	case KSTAT_TYPE_IO:	return sizeof(kstat_io_t);
	default:		panic("kstat: unknown type %d", type);
	}
}

kstat_t *
kstat_create(const char *module, int instance __unused, const char *name,
    const char *cls __unused, unsigned char type, unsigned int ndata,
    unsigned char flags)
{
	kstat_t *ksp;

	ksp = malloc(sizeof(*ksp), M_KSTAT, M_WAITOK | M_ZERO);
	strlcpy(ksp->ks_module, module, sizeof(ksp->ks_module));
	strlcpy(ksp->ks_name, name, sizeof(ksp->ks_name));
	ksp->ks_type = type;
	ksp->ks_flags = flags;
	ksp->ks_ndata = ndata;
	ksp->ks_data_size = data_size(type, ndata);
	if (!(flags & KSTAT_FLAG_VIRTUAL) && ksp->ks_data_size > 0)
		ksp->ks_data = malloc(ksp->ks_data_size, M_KSTAT,
		    M_WAITOK | M_ZERO);
	return (ksp);
}

void
kstat_install(kstat_t *ksp __unused)
{
}

void
kstat_delete(kstat_t *ksp)
{

	if (!(ksp->ks_flags & KSTAT_FLAG_VIRTUAL))
		free(ksp->ks_data, M_KSTAT);
	free(ksp, M_KSTAT);
}

void
kstat_set_raw_ops(kstat_t *ksp __unused,
    int (*headers)(char *, size_t) __unused,
    int (*data)(char *, size_t, void *) __unused,
    void *(*addr)(kstat_t *, loff_t) __unused)
{
}

void
kstat_set_seq_raw_ops(kstat_t *ksp __unused,
    int (*headers)(struct seq_file *) __unused,
    int (*data)(char *, size_t, void *) __unused,
    void *(*addr)(kstat_t *, loff_t) __unused)
{
}
