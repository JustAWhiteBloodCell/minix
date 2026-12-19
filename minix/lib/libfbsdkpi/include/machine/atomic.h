/*
 * machine/atomic.h of libfbsdkpi: the atomic operations of FreeBSD
 * (amd64/include/atomic.h) for a process.
 *
 * With _KERNEL, the store-load barrier of a sequentially consistent fence
 * (__storeload_barrier(), atomic_thread_fence_seq_cst()) writes a word of
 * the per-CPU data at %gs:OFFSETOF_MONITORBUF. A process has no per-CPU
 * data at %gs, thus the shim includes the FreeBSD header without _KERNEL:
 * the barrier then writes a word of the red zone of the stack. The other
 * parts of the header are the same with and without _KERNEL.
 */
#ifndef _FBSDKPI_MACHINE_ATOMIC_H_
#define	_FBSDKPI_MACHINE_ATOMIC_H_

#ifdef _KERNEL
#undef _KERNEL
#include <amd64/include/atomic.h>
#define	_KERNEL 1
#else
#include <amd64/include/atomic.h>
#endif

#endif /* !_FBSDKPI_MACHINE_ATOMIC_H_ */
