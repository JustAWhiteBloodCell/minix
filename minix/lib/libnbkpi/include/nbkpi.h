/*
 * The NetBSD kernel programming interface for MINIX-CS driver processes.
 *
 * A driver process compiles NetBSD kernel sources with this header. It
 * includes the user headers first, without _KERNEL, and then defines
 * _KERNEL for the NetBSD sources. The headers in this directory (for
 * example <sys/device.h> and <sys/bus.h>) take the place of the NetBSD
 * kernel headers and include only this file.
 *
 * The driver process has one thread. Interrupt handlers run in the main
 * loop, between requests, so locks only check their use.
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
#include <minix/sef.h>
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

#ifndef ISSET
#define SET(t, f)		((t) |= (f))
#define ISSET(t, f)		((t) & (f))
#define CLR(t, f)		((t) &= ~(f))
#endif

/* The clock of the timeouts of cv_timedwait: milliseconds. */
#define hz			1000
#undef mstohz
#define mstohz(ms)		(ms)

void	delay(unsigned int);
#define DELAY(us)		delay(us)

void	aprint_normal(const char *, ...) __printflike(1, 2);
void	aprint_naive(const char *, ...) __printflike(1, 2);
void	aprint_error(const char *, ...) __printflike(1, 2);
void	aprint_debug(const char *, ...) __printflike(1, 2);
void	aprint_verbose(const char *, ...) __printflike(1, 2);

/* ------------------------------------------------------------------ */
/* kmem.h                                                             */

typedef unsigned int km_flag_t;
#define KM_SLEEP		0x01
#define KM_NOSLEEP		0x02

void	*kmem_alloc(size_t, km_flag_t);
void	*kmem_zalloc(size_t, km_flag_t);
void	kmem_free(void *, size_t);

/* ------------------------------------------------------------------ */
/* intr.h, mutex.h, condvar.h, kthread.h                              */

#define IPL_NONE		0
#define IPL_SOFTCLOCK		1
#define IPL_VM			2
#define IPL_AUDIO		3
#define IPL_SCHED		4
#define IPL_HIGH		5

typedef enum { MUTEX_DEFAULT, MUTEX_SPIN, MUTEX_ADAPTIVE } kmutex_type_t;

typedef struct kmutex {
	const char	*mtx_where;	/* holder, for the assertions */
	int		mtx_ipl;
	bool		mtx_held;
} kmutex_t;

void	mutex_init(kmutex_t *, kmutex_type_t, int);
void	mutex_destroy(kmutex_t *);
void	mutex_enter(kmutex_t *);
void	mutex_exit(kmutex_t *);
int	mutex_owned(const kmutex_t *);
#define mutex_spin_enter(m)	mutex_enter(m)
#define mutex_spin_exit(m)	mutex_exit(m)

typedef struct kcondvar {
	const char	*cv_wmesg;
} kcondvar_t;

void	cv_init(kcondvar_t *, const char *);
void	cv_destroy(kcondvar_t *);
void	cv_wait(kcondvar_t *, kmutex_t *);
int	cv_timedwait(kcondvar_t *, kmutex_t *, int);
void	cv_signal(kcondvar_t *);
void	cv_broadcast(kcondvar_t *);

typedef struct lwp lwp_t;
#define PRI_NONE		(-1)
#define KTHREAD_MPSAFE		0x01
#define KTHREAD_MUSTJOIN	0x20

int	kthread_create(int, int, void *, void (*)(void *), void *, lwp_t **,
	    const char *, ...) __printflike(7, 8);
void	kthread_exit(int) __dead;
int	kthread_join(lwp_t *);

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

typedef struct device *device_t;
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
	int		(*ca_activate)(device_t, int);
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

#define DVA_SYSTEM		0
#define DVACT_DEACTIVATE	1

struct device {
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

device_t config_found(device_t, void *, cfprint_t, const struct cfargs *);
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
	int	d_flag;
};
#define D_OTHER			0x0000
#define D_MPSAFE		0x0100
#define noread			NULL
#define nowrite			NULL
#define nostop			NULL
#define notty			NULL
#define nopoll			NULL
#define nommap			NULL
#define nokqfilter		NULL
#define nodiscard		NULL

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
