#include "syslib.h"

int sys_exec(endpoint_t proc_ep, vir_bytes stack_ptr, vir_bytes progname,
	vir_bytes pc, vir_bytes ps_str, vir_bytes tls)
{
/* Set the start state of a process (a new program or a new thread), and let
 * it run. The kernel sets the TLS base before the process can run.
 */

	message m;

	m.m_lsys_krn_sys_exec.endpt = proc_ep;
	m.m_lsys_krn_sys_exec.stack = stack_ptr;
	m.m_lsys_krn_sys_exec.name = progname;
	m.m_lsys_krn_sys_exec.ip = pc;
	m.m_lsys_krn_sys_exec.ps_str = ps_str;
	m.m_lsys_krn_sys_exec.tls = tls;

	return _kernel_call(SYS_EXEC, &m);
}
