/*
 * The NetBSD kernel programming interface for MINIX-CS driver processes.
 *
 * A driver process compiles NetBSD kernel sources with this header. It
 * includes the user headers first, without _KERNEL, and then defines
 * _KERNEL and _KERNEL_OPT for the NetBSD sources. The headers in this
 * directory (for example <sys/device.h> and <sys/bus.h>) take the place of
 * the NetBSD kernel headers and include only this file.
 *
 * The NetBSD code runs in threads of libmthread: a thread for each
 * request of VFS, a thread for the interrupt handlers, a thread for the
 * soft interrupts and the callouts, and the kernel threads of the drivers.
 * The threads are cooperative: a thread runs until it waits for a lock,
 * a condition variable or new work (see thread.c).
 */
#ifndef _NBKPI_H_
#define _NBKPI_H_

#ifdef _KERNEL
#error "include nbkpi.h before _KERNEL is defined"
#endif

/*
 * A system process: the error numbers are negative (<sys/errno.h>), as
 * libchardriver and the other MINIX libraries need them.
 */
#define _SYSTEM 1

#include <sys/types.h>
#include <sys/param.h>
#include <sys/cdefs.h>
#include <sys/endian.h>
#include <sys/errno.h>
#include <sys/fcntl.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/audioio.h>
#include <sys/event.h>
#include <sys/poll.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <sys/uio.h>
#include <syslog.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <prop/proplib.h>

#include <minix/config.h>
#include <minix/const.h>
#include <minix/type.h>
#include <minix/ipc.h>
#include <minix/com.h>
#include <minix/endpoint.h>
#include <minix/syslib.h>
#include <minix/sysutil.h>
#include <minix/vm.h>
#include <machine/vm.h>
#include <minix/sef.h>
#include <minix/mthread.h>
#include <minix/chardriver.h>
#include <minix/safecopies.h>
#include <signal.h>

/* Kernel declarations in the user headers (sys/audioio.h). */
#if BYTE_ORDER == LITTLE_ENDIAN
#define AUDIO_ENCODING_SLINEAR_NE AUDIO_ENCODING_SLINEAR_LE
#define AUDIO_ENCODING_ULINEAR_NE AUDIO_ENCODING_ULINEAR_LE
#define AUDIO_ENCODING_SLINEAR_OE AUDIO_ENCODING_SLINEAR_BE
#define AUDIO_ENCODING_ULINEAR_OE AUDIO_ENCODING_ULINEAR_BE
#else
#define AUDIO_ENCODING_SLINEAR_NE AUDIO_ENCODING_SLINEAR_BE
#define AUDIO_ENCODING_ULINEAR_NE AUDIO_ENCODING_ULINEAR_BE
#define AUDIO_ENCODING_SLINEAR_OE AUDIO_ENCODING_SLINEAR_LE
#define AUDIO_ENCODING_ULINEAR_OE AUDIO_ENCODING_ULINEAR_LE
#endif

#define _KERNEL 1

/*
 * The NetBSD sources include the headers of the kernel options
 * (opt_*.h), which the driver gives.
 */
#define _KERNEL_OPT 1

struct lwp;
struct proc;

/* ------------------------------------------------------------------ */
/* systm.h, kernel.h: messages, assertions, time.                     */

#undef __KERNEL_RCSID
#define __KERNEL_RCSID(n, s)	struct __hack

#define KASSERT(e)							\
	((e) ? (void)0 : panic("%s:%d: assertion \"%s\" failed",	\
	    __FILE__, __LINE__, #e))
#define KASSERTMSG(e, ...)						\
	((e) ? (void)0 : panic(__VA_ARGS__))
#define CTASSERT(e)		__CTASSERT(e)

/*
 * The kernel return values that are not errors for the caller. ERESTART
 * of <sys/errno.h> has an other meaning for MINIX, but no MINIX library
 * gives it to the driver; file.c changes it into EINTR for VFS.
 */
#define EJUSTRETURN		(_SIGN 1002)
#define EPASSTHROUGH		(_SIGN 1003)
#define EDUPFD			(_SIGN 1004)
#define EMOVEFD			(_SIGN 1005)

#define FNONBLOCK		O_NONBLOCK
#define FMASK			(FREAD | FWRITE | O_NONBLOCK | O_APPEND)
#define IO_NDELAY		0x00010

#define __read_mostly
#define __cacheline_aligned

#ifndef ISSET
#define SET(t, f)		((t) |= (f))
#define ISSET(t, f)		((t) & (f))
#define CLR(t, f)		((t) &= ~(f))
#endif

/* The clock ticks per second (sys_hz()), for the timeouts. */
extern int hz;
#undef mstohz
#define mstohz(ms)		((int)(((int64_t)(ms) * hz + 999) / 1000))

void	delay(unsigned int);
#define DELAY(us)		delay(us)

void	aprint_normal(const char *, ...) __printflike(1, 2);
void	aprint_naive(const char *, ...) __printflike(1, 2);
void	aprint_error(const char *, ...) __printflike(1, 2);
void	aprint_debug(const char *, ...) __printflike(1, 2);
void	aprint_verbose(const char *, ...) __printflike(1, 2);

#ifndef PAGE_SIZE
#define PAGE_SIZE		I386_PAGE_SIZE
#endif

/* The functions of libkern. */
#define uimin(a, b)		((u_int)(a) < (u_int)(b) ? (u_int)(a) : (u_int)(b))
#define uimax(a, b)		((u_int)(a) > (u_int)(b) ? (u_int)(a) : (u_int)(b))
#define imin(a, b)		((int)(a) < (int)(b) ? (int)(a) : (int)(b))
#define imax(a, b)		((int)(a) > (int)(b) ? (int)(a) : (int)(b))

/* ------------------------------------------------------------------ */
/* kmem.h                                                             */

typedef unsigned int km_flag_t;
#define KM_SLEEP		0x01
#define KM_NOSLEEP		0x02

/* malloc(9), with the names of the NetBSD kernel. */
#define M_WAITOK		0x0000
#define M_NOWAIT		0x0001
#define M_ZERO			0x0002
void	*kern_malloc(unsigned long, int);
void	*kern_realloc(void *, unsigned long, int);
void	kern_free(void *);

void	*kmem_alloc(size_t, km_flag_t);
void	*kmem_zalloc(size_t, km_flag_t);
void	kmem_free(void *, size_t);

/* ------------------------------------------------------------------ */
/* intr.h, mutex.h, condvar.h, kthread.h, lwp.h, proc.h               */

#define IPL_NONE		0
#define IPL_SOFTCLOCK		1
#define IPL_SOFTSERIAL		2
#define IPL_VM			3
#define IPL_AUDIO		4
#define IPL_SCHED		5
#define IPL_HIGH		6

typedef enum { MUTEX_DEFAULT, MUTEX_SPIN, MUTEX_ADAPTIVE } kmutex_type_t;

typedef struct kmutex {
	mthread_mutex_t	mtx_mutex;
	struct lwp	*mtx_owner;	/* for mutex_owned() */
	int		mtx_ipl;
} kmutex_t;

void	mutex_init(kmutex_t *, kmutex_type_t, int);
void	mutex_destroy(kmutex_t *);
void	mutex_enter(kmutex_t *);
void	mutex_exit(kmutex_t *);
int	mutex_tryenter(kmutex_t *);
int	mutex_owned(const kmutex_t *);
kmutex_t *mutex_obj_alloc(kmutex_type_t, int);
void	mutex_obj_free(kmutex_t *);
/* A spin loop must let the other threads run (see thread.c). */
#define SPINLOCK_BACKOFF_HOOK	((void)mthread_yield())
#define mutex_spin_enter(m)	mutex_enter(m)
#define mutex_spin_exit(m)	mutex_exit(m)

typedef struct kcondvar {
	mthread_cond_t	cv_cond;
	const char	*cv_wmesg;
} kcondvar_t;

void	cv_init(kcondvar_t *, const char *);
void	cv_destroy(kcondvar_t *);
void	cv_wait(kcondvar_t *, kmutex_t *);
int	cv_wait_sig(kcondvar_t *, kmutex_t *);
int	cv_timedwait(kcondvar_t *, kmutex_t *, int);
int	cv_timedwait_sig(kcondvar_t *, kmutex_t *, int);
void	cv_signal(kcondvar_t *);
void	cv_broadcast(kcondvar_t *);
bool	cv_has_waiters(kcondvar_t *);

struct proc {
	pid_t		p_pid;
};
typedef struct proc proc_t;

/*
 * The driver cannot send signals to the processes of its files (FIOASYNC):
 * proc_find() finds no process.
 */
extern kmutex_t proc_lock;
#define proc_find(pid)		((void)(pid), (struct proc *)NULL)
#define psignal(p, sig)		((void)(p), (void)(sig))

/*
 * A thread of the NetBSD code. For a request of VFS, the thread has the
 * request: the caller, the minor number and the request ID.
 */
typedef struct lwp {
	mthread_thread_t l_thread;
	struct proc	l_proc0;
	struct proc	*l_proc;
	int		l_lid;
	kauth_cred_t	l_cred;		/* the caller of the request */
	endpoint_t	l_endpt;	/* the caller of the request */
	devminor_t	l_minor;	/* the minor number of the request */
	cdev_id_t	l_id;		/* the request ID */
	unsigned int	l_selops;	/* select: the operations to notify */
	bool		l_cancelled;	/* VFS cancelled the request */
	kcondvar_t	*l_waitcv;	/* the condition variable of a wait */
	struct file	*l_file;	/* the file of fd_clone() in an open */
	void		(*l_func)(void *);	/* kernel thread */
	void		*l_arg;
} lwp_t;

lwp_t	*nbkpi_curlwp(void);
#define curlwp			(nbkpi_curlwp())
#define curproc			(curlwp->l_proc)
#define curlwp_bind()		0
#define curlwp_bindx(b)		((void)(b))
#define kpreempt_disable()	((void)0)
#define kpreempt_enable()	((void)0)
bool	cpu_intr_p(void);
bool	cpu_softintr_p(void);

#define PRI_NONE		(-1)
#define KTHREAD_MPSAFE		0x01
#define KTHREAD_MUSTJOIN	0x20

int	kthread_create(int, int, void *, void (*)(void *), void *, lwp_t **,
	    const char *, ...) __printflike(7, 8);
void	kthread_exit(int) __dead;
int	kthread_join(lwp_t *);

/* Soft interrupts: the soft interrupt thread runs them. */
#define SOFTINT_CLOCK		0x01
#define SOFTINT_SERIAL		0x02
#define SOFTINT_MPSAFE		0x100
void	*softint_establish(u_int, void (*)(void *), void *);
void	softint_disestablish(void *);
void	softint_schedule(void *);

/* Callouts: timers that run a function in the soft interrupt thread. */
typedef struct callout {
	void		(*c_func)(void *);
	void		*c_arg;
	struct nbkpi_timer *c_timer;
	bool		c_pending;	/* the callout is scheduled */
	bool		c_running;	/* the function runs */
	struct callout	*c_next;
} callout_t;

#define CALLOUT_MPSAFE		0x01
void	callout_init(callout_t *, u_int);
void	callout_destroy(callout_t *);
void	callout_setfunc(callout_t *, void (*)(void *), void *);
void	callout_reset(callout_t *, int, void (*)(void *), void *);
void	callout_schedule(callout_t *, int);
bool	callout_stop(callout_t *);
bool	callout_halt(callout_t *, kmutex_t *);
bool	callout_pending(callout_t *);

/* Serialization and passive references: the threads are cooperative. */
typedef struct pserialize *pserialize_t;
#define pserialize_create()	((pserialize_t)1)
#define pserialize_destroy(p)	((void)(p))
#define pserialize_perform(p)	((void)(p))
#define pserialize_read_enter()	0
#define pserialize_read_exit(s)	((void)(s))
struct psref { int unused; };
struct psref_target { int unused; };
struct psref_class;
#define psref_class_create(n, ipl) ((struct psref_class *)1)
#define psref_class_destroy(c)	((void)(c))
#define psref_target_init(t, c)	((void)(t), (void)(c))
#define psref_target_destroy(t, c) ((void)(t), (void)(c))
#define psref_acquire(r, t, c)	((void)(r), (void)(t), (void)(c))
#define psref_release(r, t, c)	((void)(r), (void)(t), (void)(c))
#define psref_held(t, c)	true

/* Atomic operations and memory barriers. */
#define atomic_load_relaxed(p)	__atomic_load_n((p), __ATOMIC_RELAXED)
#define atomic_load_acquire(p)	__atomic_load_n((p), __ATOMIC_ACQUIRE)
#define atomic_store_relaxed(p, v) __atomic_store_n((p), (v), __ATOMIC_RELAXED)
#define atomic_store_release(p, v) __atomic_store_n((p), (v), __ATOMIC_RELEASE)
#define atomic_swap_32(p, v)	__atomic_exchange_n((p), (v), __ATOMIC_SEQ_CST)
#define atomic_swap_uint(p, v)	__atomic_exchange_n((p), (v), __ATOMIC_SEQ_CST)
#define atomic_inc_uint(p)	((void)__atomic_add_fetch((p), 1, __ATOMIC_SEQ_CST))
#define atomic_dec_uint(p)	((void)__atomic_sub_fetch((p), 1, __ATOMIC_SEQ_CST))
#define membar_acquire()	__atomic_thread_fence(__ATOMIC_ACQUIRE)
#define membar_release()	__atomic_thread_fence(__ATOMIC_RELEASE)
#define membar_sync()		__atomic_thread_fence(__ATOMIC_SEQ_CST)
#define membar_producer()	membar_release()
#define membar_consumer()	membar_acquire()

/* ------------------------------------------------------------------ */
/* kauth.h                                                            */

struct kauth_cred {
	int		cr_refs;
	uid_t		cr_euid;
	gid_t		cr_egid;
};
kauth_cred_t kauth_cred_get(void);
void	kauth_cred_hold(kauth_cred_t);
void	kauth_cred_free(kauth_cred_t);
uid_t	kauth_cred_geteuid(kauth_cred_t);
gid_t	kauth_cred_getegid(kauth_cred_t);

/* ------------------------------------------------------------------ */
/* module.h                                                           */

typedef enum {
	MODULE_CMD_INIT, MODULE_CMD_FINI, MODULE_CMD_STAT,
	MODULE_CMD_AUTOUNLOAD
} modcmd_t;

#define MODULE_CLASS_ANY	0
#define MODULE_CLASS_MISC	1
#define MODULE_CLASS_DRIVER	2

void	nbkpi_module_register(const char *, int (*)(modcmd_t, void *));
int	module_autoload(const char *, int);

/*
 * MODULE() registers the module command of a file. module_autoload()
 * runs the MODULE_CMD_INIT command of a registered module: the verbose
 * device names use this.
 */
#define MODULE(class, name, required)					\
static int name##_modcmd(modcmd_t, void *);				\
static void __attribute__((__constructor__, __used__))		\
name##_modregister(void)						\
{									\
	nbkpi_module_register(#name, name##_modcmd);			\
}

/* ------------------------------------------------------------------ */
/* device.h: autoconfiguration                                        */

/*
 * A device. The name differs from the NetBSD name: <minix/driver.h> has a
 * struct device. The NetBSD code uses only device_t.
 */
typedef struct nbkpi_device *device_t;
enum devact { DVACT_DEACTIVATE };
typedef struct cfdata *cfdata_t;
typedef struct cfattach cfattach_t;
typedef int (*cfprint_t)(void *, const char *);
typedef int (*cfsubmatch_t)(device_t, cfdata_t, const int *, void *);

struct cfattach {
	const char	*ca_name;
	size_t		ca_devsize;
	int		(*ca_match)(device_t, cfdata_t, void *);
	void		(*ca_attach)(device_t, device_t, void *);
	int		(*ca_detach)(device_t, int);
	int		(*ca_activate)(device_t, enum devact);
	int		(*ca_rescan)(device_t, const char *, const int *);
	void		(*ca_childdetached)(device_t, device_t);
};

#define CFATTACH_DECL2_NEW(name, ddsize, matfn, attfn, detfn, actfn,	\
	    rescanfn, chdetfn)						\
struct cfattach name##_ca = {						\
	.ca_name = #name, .ca_devsize = ddsize, .ca_match = matfn,	\
	.ca_attach = attfn, .ca_detach = detfn, .ca_activate = actfn,	\
	.ca_rescan = rescanfn, .ca_childdetached = chdetfn		\
}
#define CFATTACH_DECL3_NEW(name, ddsize, matfn, attfn, detfn, actfn,	\
	    rescanfn, chdetfn, flags)					\
	CFATTACH_DECL2_NEW(name, ddsize, matfn, attfn, detfn, actfn,	\
	    rescanfn, chdetfn)
#define DVF_DETACH_SHUTDOWN	0x0004
#define CFATTACH_DECL_NEW(name, ddsize, matfn, attfn, detfn, actfn)	\
	CFATTACH_DECL2_NEW(name, ddsize, matfn, attfn, detfn, actfn,	\
	    NULL, NULL)

/* A driver: the name of its devices, for example "hdafg". */
struct cfdriver {
	const char	*cd_name;
	int		cd_nunits;
	device_t	*cd_devs;
};

/*
 * A line of the configuration: the driver "cf_name" attaches with
 * "cf_atname" to a device of the driver "cf_pname".
 */
struct cfdata {
	const char	*cf_name;
	const char	*cf_atname;
	const char	*cf_pname;
	struct cfdriver	*cf_driver;
	struct cfattach	*cf_attach;
	int		cf_loc[1];
};

struct nbkpi_device {
	struct cfdriver	*dv_cfdriver;
	struct cfattach	*dv_cfattach;
	device_t	dv_parent;
	int		dv_unit;
	char		dv_xname[16];
	void		*dv_private;
	prop_dictionary_t dv_properties;
	bool		dv_active;
	device_t	dv_next;	/* the list of all devices */
};

struct cfargs {
	uintptr_t	cfargs_version;
	cfsubmatch_t	submatch;
	int		(*search)(device_t, cfdata_t, const int *, void *);
	const char	*iattr;
	const int	*locators;
	uintptr_t	devhandle;
};
#define CFARGS(...)	(&(const struct cfargs){ .cfargs_version = 2, __VA_ARGS__ })
#define CFARGS_NONE	NULL

#define QUIET		0
#define UNCONF		1
#define UNSUPP		2

#define DETACH_FORCE	0x01
#define DETACH_QUIET	0x02

typedef int (*cfsearch_t)(device_t, cfdata_t, const int *, void *);

device_t config_found(device_t, void *, cfprint_t, const struct cfargs *);
void	config_search(device_t, void *, const struct cfargs *);
bool	config_probe(device_t, cfdata_t, void *);
device_t config_attach(device_t, cfdata_t, void *, cfprint_t,
	    const struct cfargs *);
int	config_detach(device_t, int);
int	config_detach_children(device_t, int);
int	config_stdsubmatch(device_t, cfdata_t, const int *, void *);
int	config_match(device_t, cfdata_t, void *);
device_t config_attach_root(struct cfdriver *, struct cfattach *, int);
void	config_register(struct cfdata *);

void	*device_private(device_t);
const char *device_xname(device_t);
int	device_unit(device_t);
device_t device_parent(device_t);
bool	device_is_active(device_t);
bool	device_is_a(device_t, const char *);
prop_dictionary_t device_properties(device_t);
device_t device_lookup(struct cfdriver *, int);
void	*device_lookup_private(struct cfdriver *, int);
#define device_lookup_acquire(cd, unit)	device_lookup((cd), (unit))
#define device_release(dv)		((void)(dv))

/* The activity of a device, for power management: not used. */
typedef int devactive_t;
#define DVA_SYSTEM		0
#define device_active(dv, t)		((void)(dv), (void)(t))
#define device_active_register(dv, f)	((void)(dv), (void)(f), true)
#define device_active_deregister(dv, f)	((void)(dv), (void)(f))

#define aprint_normal_dev(dv, ...)					\
	(aprint_normal("%s: ", device_xname(dv)), aprint_normal(__VA_ARGS__))
#define aprint_error_dev(dv, ...)					\
	(aprint_error("%s: ", device_xname(dv)), aprint_error(__VA_ARGS__))
#define aprint_debug_dev(dv, ...)					\
	(aprint_debug("%s: ", device_xname(dv)), aprint_debug(__VA_ARGS__))
#define aprint_verbose_dev(dv, ...)					\
	(aprint_verbose("%s: ", device_xname(dv)), aprint_verbose(__VA_ARGS__))
#define device_printf(dv, ...)						\
	(printf("%s: ", device_xname(dv)), printf(__VA_ARGS__))

struct device_compatible_entry {
	union {
		uintptr_t	id;
		const char	*compat;
	};
	union {
		const void	*data;
		uintptr_t	value;
	};
};
#define DEVICE_COMPAT_EOL	{ .compat = NULL }

/* Power management: MINIX-CS does not suspend devices. */
typedef struct pmf_qual pmf_qual_t;
#define pmf_device_register(dv, s, r)	((void)(dv), true)
#define pmf_device_deregister(dv)	((void)(dv))
#define pmf_device_suspend(dv, q)	((void)(dv), true)
#define pmf_device_resume(dv, q)	((void)(dv), true)
#define pmf_event_register(dv, e, h, g)	((void)(dv), true)
#define pmf_event_deregister(dv, e, h, g) ((void)(dv))

/* ------------------------------------------------------------------ */
/* conf.h: character devices                                          */

#define dev_type_open(n)	int n(dev_t, int, int, struct lwp *)
#define dev_type_close(n)	int n(dev_t, int, int, struct lwp *)
#define dev_type_read(n)	int n(dev_t, struct uio *, int)
#define dev_type_write(n)	int n(dev_t, struct uio *, int)
#define dev_type_ioctl(n)	int n(dev_t, u_long, void *, int, struct lwp *)
#define dev_type_poll(n)	int n(dev_t, int, struct lwp *)

struct uio;

struct cdevsw {
	int	(*d_open)(dev_t, int, int, struct lwp *);
	int	(*d_close)(dev_t, int, int, struct lwp *);
	int	(*d_read)(dev_t, struct uio *, int);
	int	(*d_write)(dev_t, struct uio *, int);
	int	(*d_ioctl)(dev_t, u_long, void *, int, struct lwp *);
	void	(*d_stop)(void *, int);
	void	*(*d_tty)(dev_t);
	int	(*d_poll)(dev_t, int, struct lwp *);
	int	(*d_mmap)(dev_t, off_t, int);
	int	(*d_kqfilter)(dev_t, void *);
	int	(*d_discard)(dev_t, off_t, off_t);
	struct cfdriver *d_cfdriver;
	int	(*d_devtounit)(dev_t);
	int	d_flag;
};
#define D_OTHER			0x0000
#define D_MPSAFE		0x0100
#define noopen			NULL
#define noclose			NULL
#define noioctl			NULL
#define noread			NULL
#define nowrite			NULL
#define nostop			NULL
#define notty			NULL
#define nopoll			NULL
#define nommap			NULL
#define nokqfilter		NULL
#define nodiscard		NULL

/* The device files of a driver: VFS makes them (MAKEDEV). */
#define VCHR			2
#define cdevsw_lookup_major(c)	((void)(c), 0)
#define vdevgone(maj, lo, hi, t) ((void)(maj), (void)(lo), (void)(hi))

/* ------------------------------------------------------------------ */
/* bus.h: registers and DMA                                           */

typedef uintptr_t bus_addr_t;
typedef size_t bus_size_t;
typedef int bus_space_tag_t;		/* not used: memory only */
typedef uintptr_t bus_space_handle_t;

#define BUS_SPACE_MAP_LINEAR		0x02
#define BUS_SPACE_MAP_PREFETCHABLE	0x04
#define BUS_SPACE_BARRIER_READ		0x01
#define BUS_SPACE_BARRIER_WRITE		0x02

#define __BUS_SPACE_RW(n, t)						\
static __inline t							\
bus_space_read_##n(bus_space_tag_t tag, bus_space_handle_t h,		\
    bus_size_t o)							\
{									\
	(void)tag;							\
	return *(volatile t *)(h + o);					\
}									\
static __inline void							\
bus_space_write_##n(bus_space_tag_t tag, bus_space_handle_t h,		\
    bus_size_t o, t v)							\
{									\
	(void)tag;							\
	*(volatile t *)(h + o) = v;					\
}
__BUS_SPACE_RW(1, uint8_t)
__BUS_SPACE_RW(2, uint16_t)
__BUS_SPACE_RW(4, uint32_t)
#undef __BUS_SPACE_RW

static __inline void
bus_space_barrier(bus_space_tag_t t, bus_space_handle_t h, bus_size_t o,
    bus_size_t l, int f)
{
	(void)t; (void)h; (void)o; (void)l; (void)f;
	__asm volatile("mfence" ::: "memory");
}

void	bus_space_unmap(bus_space_tag_t, bus_space_handle_t, bus_size_t);

typedef struct nbkpi_dma_tag *bus_dma_tag_t;

typedef struct {
	bus_addr_t	ds_addr;
	bus_size_t	ds_len;
	void		*_ds_vaddr;	/* the mapping of alloc_contig */
} bus_dma_segment_t;

typedef struct bus_dmamap {
	bus_size_t	dm_maxsegsz;
	bus_size_t	dm_mapsize;
	int		dm_nsegs;
	bus_dma_segment_t dm_segs[1];
} *bus_dmamap_t;

#define BUS_DMA_WAITOK		0x000
#define BUS_DMA_NOWAIT		0x001
#define BUS_DMA_ALLOCNOW	0x002
#define BUS_DMA_COHERENT	0x004
#define BUS_DMA_NOCACHE		0x008
#define BUS_DMA_WRITE		0x400
#define BUS_DMA_READ		0x800

#define BUS_DMASYNC_PREREAD	0x01
#define BUS_DMASYNC_POSTREAD	0x02
#define BUS_DMASYNC_PREWRITE	0x04
#define BUS_DMASYNC_POSTWRITE	0x08

int	bus_dmamem_alloc(bus_dma_tag_t, bus_size_t, bus_size_t, bus_size_t,
	    bus_dma_segment_t *, int, int *, int);
void	bus_dmamem_free(bus_dma_tag_t, bus_dma_segment_t *, int);
int	bus_dmamem_map(bus_dma_tag_t, bus_dma_segment_t *, int, size_t,
	    void **, int);
void	bus_dmamem_unmap(bus_dma_tag_t, void *, size_t);
int	bus_dmamap_create(bus_dma_tag_t, bus_size_t, int, bus_size_t,
	    bus_size_t, int, bus_dmamap_t *);
void	bus_dmamap_destroy(bus_dma_tag_t, bus_dmamap_t);
int	bus_dmamap_load(bus_dma_tag_t, bus_dmamap_t, void *, bus_size_t,
	    struct proc *, int);
void	bus_dmamap_unload(bus_dma_tag_t, bus_dmamap_t);
void	bus_dmamap_sync(bus_dma_tag_t, bus_dmamap_t, bus_addr_t, bus_size_t,
	    int);

/* ------------------------------------------------------------------ */
/* uio.h, file.h, filedesc.h: the files of the driver                 */

/* enum uio_rw (UIO_READ, UIO_WRITE) is in <sys/uio.h>. */

/* The data of a read or a write request: a grant of the caller. */
struct uio {
	endpoint_t	uio_endpt;
	cp_grant_id_t	uio_grant;
	vir_bytes	uio_goffset;	/* the next byte in the grant */
	size_t		uio_resid;	/* the bytes that are not copied */
	off_t		uio_offset;
	enum uio_rw	uio_rw;
};

int	uiomove(void *, size_t, struct uio *);

struct file;
struct knote;
struct uvm_object;
struct audio_file;

struct fileops {
	const char *fo_name;
	int	(*fo_read)(struct file *, off_t *, struct uio *, kauth_cred_t,
		    int);
	int	(*fo_write)(struct file *, off_t *, struct uio *, kauth_cred_t,
		    int);
	int	(*fo_ioctl)(struct file *, u_long, void *);
	int	(*fo_fcntl)(struct file *, u_int, void *);
	int	(*fo_poll)(struct file *, int);
	int	(*fo_stat)(struct file *, struct stat *);
	int	(*fo_close)(struct file *);
	int	(*fo_kqfilter)(struct file *, struct knote *);
	void	(*fo_restart)(struct file *);
	int	(*fo_mmap)(struct file *, off_t *, size_t, int, int *, int *,
		    struct uvm_object **, int *);
};

/*
 * A file of a cloned device: VFS uses the minor number f_minor for it
 * (CDEV_CLONED).
 */
struct file {
	u_int		f_flag;
	const struct fileops *f_ops;
	union {
		void		*fd_data;
		struct audio_file *fd_audioctx;
	} f_undata;
	kauth_cred_t	f_cred;
	devminor_t	f_minor;
	bool		f_open;		/* fd_clone() was called */
};
#define f_data			f_undata.fd_data
#define f_audioctx		f_undata.fd_audioctx

int	fd_allocfile(struct file **, int *);
int	fd_clone(struct file *, int, int, const struct fileops *, void *);
void	fd_abort(struct proc *, struct file *, int);
int	fnullop_fcntl(struct file *, u_int, void *);
void	fnullop_restart(struct file *);

/* ------------------------------------------------------------------ */
/* select.h, selinfo.h, event.h                                       */

struct filterops {
	int	f_flags;
	int	(*f_attach)(struct knote *);
	void	(*f_detach)(struct knote *);
	int	(*f_event)(struct knote *, long);
};
#define FILTEROP_ISFD		0x01
#define FILTEROP_MPSAFE		0x02
#define NOTE_SUBMIT		0x01000000

/* kqueue: VFS of MINIX has no kqueue, so the drivers get no knotes. */
struct knote {
	const struct filterops *kn_fop;
	void		*kn_hook;
	int64_t		kn_data;
	int		kn_filter;
};

struct nbkpi_selwait;

/* The select requests that wait for an event of a device. */
struct selinfo {
	struct nbkpi_selwait *sel_waits;
};

void	selinit(struct selinfo *);
void	seldestroy(struct selinfo *);
void	selrecord(lwp_t *, struct selinfo *);
void	selnotify(struct selinfo *, int, long);
#define selrecord_knote(sip, kn)	((void)(sip), (void)(kn))
#define selremove_knote(sip, kn)	((void)(sip), (void)(kn))

/* ------------------------------------------------------------------ */
/* sysctl.h: the drivers make no sysctl nodes                         */

struct sysctllog;
#define SYSCTLFN_PROTO		const int *, u_int, void *, size_t *,	\
	const void *, size_t, const int *, struct lwp *,		\
	const struct sysctlnode *
#define SYSCTLFN_ARGS		const int *name, u_int namelen,		\
	void *oldp, size_t *oldlenp, const void *newp, size_t newlen,	\
	const int *oname, struct lwp *l, const struct sysctlnode *rnode
#define SYSCTLFN_CALL(node)	name, namelen, oldp, oldlenp, newp,	\
	newlen, oname, l, node

int	sysctl_createv(struct sysctllog **, int, const struct sysctlnode **,
	    const struct sysctlnode **, int, int, const char *, const char *,
	    int (*)(SYSCTLFN_PROTO), u_quad_t, void *, size_t, ...);
void	sysctl_teardown(struct sysctllog **);
int	sysctl_lookup(SYSCTLFN_PROTO);
#define SYSCTL_DESCR(s)		(s)

/* ------------------------------------------------------------------ */
/* uvm_extern.h: memory objects of the drivers                        */

typedef uintptr_t vaddr_t;
typedef int vm_prot_t;
struct vm_map;
extern struct vm_map *kernel_map;

/* An anonymous memory object (uao): zeroed memory of the process. */
struct uvm_object {
	void		*uo_mem;
	size_t		uo_size;
	int		uo_refs;
	struct uvm_object *uo_next;
};

#define UVM_PROT_RW		0x03
#define UVM_INH_NONE		0
#define UVM_ADV_RANDOM		1
#define UVM_MAPFLAG(prot, maxprot, inh, advice, flags)	0

struct uvm_object *uao_create(vsize_t, int);
void	uao_reference(struct uvm_object *);
void	uao_detach(struct uvm_object *);
int	uvm_map(struct vm_map *, vaddr_t *, vsize_t, struct uvm_object *,
	    voff_t, vsize_t, int);
int	uvm_map_pageable(struct vm_map *, vaddr_t, vaddr_t, bool, int);
void	uvm_unmap(struct vm_map *, vaddr_t, vaddr_t);

/* ------------------------------------------------------------------ */
/* The driver process                                                 */

/*
 * Run the driver process: receive the requests of VFS for the devices of
 * cdevsw, and the interrupts and the clock notifications. The minor
 * numbers from NBKPI_CLONE_MIN to NBKPI_CLONE_MAX are for cloned files.
 */
#define NBKPI_CLONE_MIN		32
#define NBKPI_CLONE_MAX		127
struct cdevsw;
void	nbkpi_task(const struct cdevsw *) __dead;

/* Run the NetBSD code of the initialization in a thread (see thread.c). */
int	nbkpi_run(int (*)(void *), void *);

/* ------------------------------------------------------------------ */
/* proplib: the NetBSD 10 names of the user library                   */

#define prop_dictionary_set_string	prop_dictionary_set_cstring
#define prop_dictionary_set_string_nocopy prop_dictionary_set_cstring_nocopy
#define prop_dictionary_get_string	prop_dictionary_get_cstring_nocopy
#define prop_number_create_unsigned	prop_number_create_unsigned_integer
#define prop_array_add_and_rel(a, o)					\
	({ bool __ok = prop_array_add((a), (o));			\
	   prop_object_release(o); __ok; })

int	prop_dictionary_copyin_ioctl(const struct plistref *, u_long,
	    prop_dictionary_t *);
int	prop_dictionary_copyout_ioctl(struct plistref *, u_long,
	    prop_dictionary_t);

#endif /* !_NBKPI_H_ */
