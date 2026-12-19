/*
 * libfbsdkpi: counter(9). A process does not have the per-CPU memory of
 * the FreeBSD kernel: a counter is one 64-bit value, and an addition is an
 * atomic operation. This file replaces sys/amd64/include/counter.h.
 */
#ifndef __MACHINE_COUNTER_H__
#define	__MACHINE_COUNTER_H__

#include <sys/types.h>
#include <machine/atomic.h>

/* The counter of COUNTER_U64_DEFINE_EARLY() before its SYSINIT. */
extern uint64_t fbsdkpi_early_counter;
#define	EARLY_COUNTER	(&fbsdkpi_early_counter)

#define	counter_enter()	do {} while (0)
#define	counter_exit()	do {} while (0)

static inline void
counter_u64_add(counter_u64_t c, int64_t inc)
{

	atomic_add_64(c, (uint64_t)inc);
}

#define	counter_u64_add_protected(c, i)	counter_u64_add(c, i)

#endif	/* ! __MACHINE_COUNTER_H__ */
