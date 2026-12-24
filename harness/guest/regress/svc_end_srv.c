/*
 * The service for svc_end.sh. It registers the sysctl subtree
 * minix.svcend. A read of minix.svcend.crash makes the service panic while
 * the MIB service waits for its reply.
 *
 * Root cause: RS took the termination signal of a service, and then ran the
 * recovery script of the service (or waited for the binary backoff) before it
 * removed the process. The process could not run (RTS_SIG_PENDING), but its
 * IPC callers stayed blocked on it. The MIB service has one thread, and it
 * waited for the reply of the dead service. Each new program does a sysctl
 * when it starts (setlocale, sysconf, getpagesize), thus the shell of the
 * recovery script waited on MIB, and the script never stopped the service.
 *
 * A read of minix.svcend.pagesize makes the first memory allocation of the
 * service, and gives the page size that getpagesize() gives in the service.
 * Root cause: getpagesize() asked the page size with a sysctl. Inside a call
 * of MIB that sysctl failed, and the allocator then looped for ever on the
 * bad page size. The read must thus come before the first output of the
 * service.
 */
#include <minix/drivers.h>
#include <minix/sysctl.h>
#include <minix/rmib.h>

static ssize_t pagesize(struct rmib_call *, struct rmib_node *,
	struct rmib_oldp *, struct rmib_newp *);
static ssize_t crash(struct rmib_call *, struct rmib_node *,
	struct rmib_oldp *, struct rmib_newp *);

static int alive = 1;

static struct rmib_node svcend_table[] = {
	[1]	= RMIB_INTPTR(RMIB_RO, &alive, "alive", "The service runs"),
	[2]	= RMIB_FUNC(CTLTYPE_INT | RMIB_RO, sizeof(int), crash,
		    "crash", "A read makes the service panic"),
	[3]	= RMIB_FUNC(CTLTYPE_INT | RMIB_RO, sizeof(int), pagesize,
		    "pagesize", "The page size after the first allocation"),
};

static struct rmib_node svcend = RMIB_NODE(RMIB_RO, svcend_table, "svcend",
    "Test of the end of a service during a sysctl");

static ssize_t
pagesize(struct rmib_call * call __unused, struct rmib_node * node __unused,
	struct rmib_oldp * oldp, struct rmib_newp * newp __unused)
{
	int v;

	free(malloc(1));
	v = getpagesize();
	return rmib_copyout(oldp, 0, &v, sizeof(v));
}

static ssize_t
crash(struct rmib_call * call __unused, struct rmib_node * node __unused,
	struct rmib_oldp * oldp __unused, struct rmib_newp * newp __unused)
{

	panic("svc_end_srv: crash on request");
}

static int
init(int type __unused, sef_init_info_t * info __unused)
{
	const int mib[] = { CTL_MINIX, CREATE_BASE - 3 };
	int r;

	if ((r = rmib_register(mib, __arraycount(mib), &svcend)) != OK)
		panic("svc_end_srv: rmib_register failed: %d", r);
	return OK;
}

int
main(void)
{
	message m;
	int r, ipc_status;

	sef_setcb_init_fresh(init);
	sef_startup();

	for (;;) {
		if ((r = sef_receive_status(ANY, &m, &ipc_status)) != OK)
			panic("svc_end_srv: sef_receive_status failed: %d", r);
		if (m.m_source == MIB_PROC_NR)
			rmib_process(&m, ipc_status);
	}
}
