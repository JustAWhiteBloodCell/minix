#include "syslib.h"

#include <string.h>
#include <minix/dtrace.h>

/* Get the number of CPUs, the TSC frequency, the kernel probes, the clock. */
int sys_dtrace_info(uint64_t *freq, int *ncpu, int *nprobes, int *hz)
{
	message m;
	int r;

	memset(&m, 0, sizeof(m));
	m.m_lsys_krn_sys_dtrace.request = DTRACE_INFO;
	if ((r = _kernel_call(SYS_DTRACE, &m)) != OK)
		return r;
	*freq = m.m_krn_lsys_sys_dtrace.freq;
	*ncpu = m.m_krn_lsys_sys_dtrace.ncpu;
	*nprobes = m.m_krn_lsys_sys_dtrace.nprobes;
	*hz = m.m_krn_lsys_sys_dtrace.hz;
	return OK;
}

/* Set the DTKE_ flags of a kernel probe; 0 disables it. */
int sys_dtrace_enable(int probe, int flags)
{
	message m;

	memset(&m, 0, sizeof(m));
	m.m_lsys_krn_sys_dtrace.request = DTRACE_ENABLE;
	m.m_lsys_krn_sys_dtrace.probe = probe;
	m.m_lsys_krn_sys_dtrace.enable = flags;
	return _kernel_call(SYS_DTRACE, &m);
}

/*
 * Copy at most count records of a CPU to addr. Return the number of records,
 * or a negative error code.
 */
int sys_dtrace_read(int cpu, vir_bytes addr, int count, uint32_t *drops)
{
	message m;
	int r;

	memset(&m, 0, sizeof(m));
	m.m_lsys_krn_sys_dtrace.request = DTRACE_READ;
	m.m_lsys_krn_sys_dtrace.cpu = cpu;
	m.m_lsys_krn_sys_dtrace.addr = addr;
	m.m_lsys_krn_sys_dtrace.count = count;
	if ((r = _kernel_call(SYS_DTRACE, &m)) != OK)
		return r;
	*drops = m.m_krn_lsys_sys_dtrace.drops;
	return m.m_krn_lsys_sys_dtrace.count;
}
