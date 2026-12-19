/*
 * counter(9) of libfbsdkpi. A counter is one 64-bit value in kernel
 * memory (see machine/counter.h of the shim).
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/counter.h>
#include <sys/kernel.h>
#include <sys/malloc.h>
#include <sys/sysctl.h>

static MALLOC_DEFINE(M_COUNTER, "counter", "counter(9)");

uint64_t fbsdkpi_early_counter;

counter_u64_t
counter_u64_alloc(int flags)
{

	return (malloc(sizeof(uint64_t), M_COUNTER, flags | M_ZERO));
}

void
counter_u64_free(counter_u64_t c)
{

	free(c, M_COUNTER);
}

void
counter_u64_zero(counter_u64_t c)
{

	atomic_store_64(c, 0);
}

uint64_t
counter_u64_fetch(counter_u64_t c)
{

	return (atomic_load_64(c));
}

void
counter_u64_sysinit(void *arg)
{
	counter_u64_t *cp = arg;

	*cp = counter_u64_alloc(M_WAITOK);
}

void
counter_u64_sysuninit(void *arg)
{
	counter_u64_t *cp = arg;

	counter_u64_free(*cp);
}

/* There is no sysctl tree: see stubs.c. */
int
sysctl_handle_counter_u64(SYSCTL_HANDLER_ARGS)
{

	return (EOPNOTSUPP);
}
