#ifndef __SPINLOCK_H__
#define __SPINLOCK_H__

/*
 * This file does not include kernel/kernel.h: kernel.h includes smp.h, and
 * smp.h needs the macros of this file.
 */
#include <machine/archtypes.h>	/* atomic_t */

typedef struct spinlock {
	atomic_t val;
} spinlock_t;

#ifndef CONFIG_SMP

#define SPINLOCK_DEFINE(name)
#define SPINLOCK_DECLARE(name)
#define spinlock_init(sl)
#define spinlock_lock(sl)
#define spinlock_unlock(sl)

#else

/* SMP */
#define SPINLOCK_DEFINE(name)	spinlock_t name;
#define SPINLOCK_DECLARE(name)	extern SPINLOCK_DEFINE(name)
#define spinlock_init(sl) do { (sl)->val = 0; } while (0)

#if CONFIG_MAX_CPUS == 1
#define spinlock_lock(sl)
#define spinlock_unlock(sl)
#else
void arch_spinlock_lock(atomic_t * sl);
void arch_spinlock_unlock(atomic_t * sl);
#define spinlock_lock(sl)	arch_spinlock_lock((atomic_t*) sl)
#define spinlock_unlock(sl)	arch_spinlock_unlock((atomic_t*) sl)
#endif


#endif /* CONFIG_SMP */

#if defined(CONFIG_SMP) && CONFIG_MAX_CPUS > 1
void bkl_lock(void);
void bkl_unlock(void);
void bkl_lock_shared(void);
void bkl_unlock_shared(void);
int bkl_is_shared(void);
void bkl_upgrade(void);
#define BKL_LOCK()	bkl_lock()
#define BKL_UNLOCK()	bkl_unlock()
#else
#define BKL_LOCK()	spinlock_lock(&big_kernel_lock)
#define BKL_UNLOCK()	spinlock_unlock(&big_kernel_lock)
#define bkl_is_shared()	0
#endif

#endif /* __SPINLOCK_H__ */
