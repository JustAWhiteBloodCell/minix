/*
 * The interface between the two parts of the dtrace driver:
 *
 * - dtrace_minix.c is in the compilation unit of the DTrace framework. It
 *   gives the kernel interfaces that the framework uses, and the providers.
 * - mxdrv.c is the MINIX driver: the device, the kernel calls, the copies to
 *   and from other processes.
 *
 * The two parts cannot share headers: the Solaris types of the framework
 * and the MINIX system types have the same names. Thus this interface uses
 * only C types.
 */
#ifndef _DTRACE_MXIF_H_
#define _DTRACE_MXIF_H_

#include <stddef.h>
#include <stdint.h>

struct dtk_record;

/*
 * Calls from mxdrv.c to the framework part. Their error codes are the
 * positive errno values of the C library; the MINIX system code (mxdrv.c,
 * compiled with _SYSTEM) uses negative errno values. dtmx_open() returns
 * the clone index, or the negated errno value.
 */
int	dtmx_init(int ncpu, int hz, uint64_t tsc_freq, int nkprobes,
	    long physpages, long pagesize);
int	dtmx_open(int minor, unsigned int uid);
int	dtmx_close(int minor);
int	dtmx_ioctl(int minor, unsigned long cmd, void *data);
void	dtmx_record(const struct dtk_record *rec);
void	dtmx_tick(void);
int	dtmx_active(void);

/* Calls from the framework part to mxdrv.c. They return 0 or an error. */
int	mxdrv_copyin(const void *uaddr, void *kaddr, size_t len);
int	mxdrv_copyout(const void *kaddr, void *uaddr, size_t len);
int	mxdrv_copyfrom(int endpt, uintptr_t uaddr, void *kaddr, size_t len);
int	mxdrv_kprobe_enable(int kprobe, int enable);
int	mxdrv_signal(int endpt, int sig);
int	mxdrv_pid(int endpt);
uint64_t mxdrv_tsc(void);
uint64_t mxdrv_walltime_ns(void);
void	mxdrv_log(const char *msg);

#endif /* _DTRACE_MXIF_H_ */
