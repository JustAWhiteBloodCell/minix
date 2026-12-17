/*
 * The dtrace driver: the device /dev/dtrace/dtrace.
 *
 * Each open of the device gives a new minor (a clone) with its own tracing
 * state. The ioctl calls go to the DTrace framework (dtrace.c). While a
 * tracing state is open, the driver reads the probe records of the kernel
 * at each clock tick and before each ioctl call, and gives them to the
 * framework. See mxif.h.
 */
#include <minix/drivers.h>
#include <minix/chardriver.h>
#include <minix/dtrace.h>
#include <minix/minlib.h>
#include <minix/vm.h>
#include <sys/ioccom.h>
#include <string.h>
#include <stdio.h>

#include "mxif.h"

static int dt_open(devminor_t minor, int access, endpoint_t user_endpt);
static int dt_close(devminor_t minor);
static int dt_ioctl(devminor_t minor, unsigned long request, endpoint_t endpt,
	cp_grant_id_t grant, int flags, endpoint_t user_endpt, cdev_id_t id);
static void dt_alarm(clock_t stamp);

static struct chardriver dt_dtab = {
	.cdr_open	= dt_open,
	.cdr_close	= dt_close,
	.cdr_ioctl	= dt_ioctl,
	.cdr_alarm	= dt_alarm,
};

#define CLONE_MINOR	0		/* the minor of /dev/dtrace/dtrace */

/*
 * This file uses the negative errno values of MINIX system code (_SYSTEM).
 * The framework part uses the positive errno values of the C library.
 * FW_ERRNO() changes the sign of an error code between the two.
 */
#define FW_ERRNO(e)	(-(e))

static int dt_ncpu;
static int dt_hz;
static endpoint_t dt_self;
static int dt_alarm_set;
static unsigned long dt_kernel_drops;	/* records that the kernel lost */

/* The process of the ioctl call that is in progress. */
static endpoint_t dt_user_endpt = NONE;

/* The records read from a ring of the kernel. */
static struct dtk_record dt_recs[DTK_RING_SIZE];

/*===========================================================================*
 *				Kernel records				     *
 *===========================================================================*/
/* Read the records of all CPUs and fire their probes. */
static void
dt_drain(void)
{
	uint32_t drops;
	int cpu, n, i;

	for (cpu = 0; cpu < dt_ncpu; cpu++) {
		n = sys_dtrace_read(cpu, (vir_bytes)dt_recs, DTK_RING_SIZE,
		    &drops);
		if (n < 0)
			continue;
		dt_kernel_drops += drops;
		for (i = 0; i < n; i++) {
			/*
			 * The records of the driver come from its own
			 * reads of the records: they are not useful.
			 */
			if (dt_recs[i].dr_endpt == dt_self &&
			    dt_recs[i].dr_probe != DTK_PROFILE_TICK)
				continue;
			dtmx_record(&dt_recs[i]);
		}
	}
}

/* While tracing is on, read the records at each clock tick. */
static void
dt_set_alarm(void)
{
	if (dtmx_active() && !dt_alarm_set) {
		if (sys_setalarm(1, 0) == OK)
			dt_alarm_set = 1;
	}
}

static void
dt_alarm(clock_t UNUSED(stamp))
{
	dt_alarm_set = 0;
	if (!dtmx_active())
		return;
	dt_drain();
	dtmx_tick();
	dt_set_alarm();
}

/*===========================================================================*
 *				Device					     *
 *===========================================================================*/
static int
dt_open(devminor_t minor, int UNUSED(access), endpoint_t user_endpt)
{
	int r;

	if (minor != CLONE_MINOR)
		return ENXIO;
	if ((r = dtmx_open(minor, getnuid(user_endpt))) < 0)
		return FW_ERRNO(-r);
	dt_set_alarm();
	/* Clone minors start at 1: minor 0 is the device node. */
	return CDEV_CLONED | (r + 1);
}

static int
dt_close(devminor_t minor)
{
	int r;

	dt_drain();
	r = dtmx_close(minor - 1);
	if (!dtmx_active() && dt_kernel_drops > 0) {
		printf("dtrace: the kernel lost %lu probe records\n",
		    dt_kernel_drops);
		dt_kernel_drops = 0;
	}
	return FW_ERRNO(r);
}

static int
dt_ioctl(devminor_t minor, unsigned long request, endpoint_t endpt,
	cp_grant_id_t grant, int UNUSED(flags), endpoint_t user_endpt,
	cdev_id_t UNUSED(id))
{
	static char data[IOCPARM_MAX];
	size_t len = IOCPARM_LEN(request);
	int r;

	if (len > sizeof(data))
		return EINVAL;
	memset(data, 0, len);
	if ((request & IOC_IN) && len > 0 &&
	    (r = sys_safecopyfrom(endpt, grant, 0, (vir_bytes)data, len)) != OK)
		return r;

	dt_drain();
	dt_user_endpt = user_endpt;
	r = dtmx_ioctl(minor - 1, request, data);
	dt_user_endpt = NONE;
	dt_set_alarm();
	if (r != 0)
		return FW_ERRNO(r);

	if ((request & IOC_OUT) && len > 0)
		return sys_safecopyto(endpt, grant, 0, (vir_bytes)data, len);
	return OK;
}

/*===========================================================================*
 *				Calls from the framework		     *
 *===========================================================================*/
int
mxdrv_copyin(const void *uaddr, void *kaddr, size_t len)
{
	if (dt_user_endpt == NONE)
		return FW_ERRNO(EFAULT);
	if (sys_datacopy(dt_user_endpt, (vir_bytes)uaddr, SELF,
	    (vir_bytes)kaddr, len) != OK)
		return FW_ERRNO(EFAULT);
	return 0;
}

int
mxdrv_copyout(const void *kaddr, void *uaddr, size_t len)
{
	if (dt_user_endpt == NONE)
		return FW_ERRNO(EFAULT);
	if (sys_datacopy(SELF, (vir_bytes)kaddr, dt_user_endpt,
	    (vir_bytes)uaddr, len) != OK)
		return FW_ERRNO(EFAULT);
	return 0;
}

/* Copy from a process in probe context: do not cause page faults. */
int
mxdrv_copyfrom(int endpt, uintptr_t uaddr, void *kaddr, size_t len)
{
	if (endpt == NONE || endpt < 0)
		return FW_ERRNO(EFAULT);
	if (sys_datacopy_try(endpt, (vir_bytes)uaddr, SELF, (vir_bytes)kaddr,
	    len) != OK)
		return FW_ERRNO(EFAULT);
	return 0;
}

int
mxdrv_kprobe_enable(int kprobe, int enable)
{
	return FW_ERRNO(sys_dtrace_enable(kprobe, enable));
}

int
mxdrv_signal(int endpt, int sig)
{
	return FW_ERRNO(sys_kill(endpt, sig));
}

/*
 * Get the process ID of an endpoint. PM knows the user processes and the
 * system services; the kernel tasks have no process ID (0).
 */
#define PIDCACHE_SIZE	256
static struct {
	endpoint_t	endpt;
	pid_t		pid;
} dt_pidcache[PIDCACHE_SIZE];

int
mxdrv_pid(int endpt)
{
	unsigned int slot = (unsigned int)endpt % PIDCACHE_SIZE;
	uid_t uid;
	gid_t gid;
	pid_t pid;

	if (endpt < 0 || endpt == NONE)
		return 0;
	if (dt_pidcache[slot].endpt == endpt && dt_pidcache[slot].pid > 0)
		return dt_pidcache[slot].pid;
	if ((pid = getepinfo(endpt, &uid, &gid)) < 0)
		return 0;
	dt_pidcache[slot].endpt = endpt;
	dt_pidcache[slot].pid = pid;
	return pid;
}

uint64_t
mxdrv_tsc(void)
{
	u64_t tsc;

	read_tsc_64(&tsc);
	return tsc;
}

uint64_t
mxdrv_walltime_ns(void)
{
	clock_t ticks, realtime;
	time_t boottime;

	if (getuptime(&ticks, &realtime, &boottime) != OK)
		return 0;
	return (uint64_t)boottime * 1000000000ULL +
	    (uint64_t)realtime * (1000000000ULL / dt_hz);
}

void
mxdrv_log(const char *msg)
{
	size_t n = strlen(msg);

	printf("dtrace: %s%s", msg, (n > 0 && msg[n - 1] == '\n') ? "" : "\n");
}

/*===========================================================================*
 *				Start					     *
 *===========================================================================*/
static int
sef_cb_init(int UNUSED(type), sef_init_info_t *UNUSED(info))
{
	struct vm_stats_info vsi;
	uint64_t freq;
	int nprobes, r;

	if ((r = sys_dtrace_info(&freq, &dt_ncpu, &nprobes, &dt_hz)) != OK) {
		printf("dtrace: the kernel has no DTrace probes (%d)\n", r);
		return r;
	}
	if ((r = vm_info_stats(&vsi)) != OK) {
		printf("dtrace: cannot get the memory size (%d)\n", r);
		return r;
	}
	dt_self = sef_self();
	if ((r = dtmx_init(dt_ncpu, dt_hz, freq, nprobes, vsi.vsi_total,
	    vsi.vsi_pagesize)) != 0) {
		printf("dtrace: cannot start the framework (%d)\n", r);
		return r;
	}
	chardriver_announce();
	return OK;
}

int
main(void)
{
	sef_setcb_init_fresh(sef_cb_init);
	sef_startup();
	chardriver_task(&dt_dtab);
	return 0;
}
