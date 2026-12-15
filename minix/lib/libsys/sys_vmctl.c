#include "syslib.h"

#include <string.h>

static int vmctl(message *m, endpoint_t who, int param)
{
  m->m_lsys_krn_sys_vmctl.who = who;
  m->m_lsys_krn_sys_vmctl.param = param;
  return _kernel_call(SYS_VMCTL, m);
}

int sys_vmctl(endpoint_t who, int param, u64_t value)
{
  message m;

  memset(&m, 0, sizeof(m));
  m.m_lsys_krn_sys_vmctl.value = value;
  return vmctl(&m, who, param);
}

/* Get the physical address of the root of the page table. */
int sys_vmctl_get_pdbr(endpoint_t who, phys_bytes *pdbr)
{
  message m;
  int r;

  memset(&m, 0, sizeof(m));
  if ((r = vmctl(&m, who, VMCTL_GET_PDBR)) == OK)
	*pdbr = m.m_lsys_krn_sys_vmctl.value;
  return r;
}

int sys_vmctl_set_addrspace(endpoint_t who, phys_bytes ptroot, void *ptroot_v)
{
  message m;

  memset(&m, 0, sizeof(m));
  m.m_lsys_krn_sys_vmctl.value = ptroot;
  m.m_lsys_krn_sys_vmctl.addr = (vir_bytes) ptroot_v;
  return vmctl(&m, who, VMCTL_SETADDRSPACE);
}

int sys_vmctl_get_memreq(endpoint_t *who, vir_bytes *mem,
        vir_bytes *len, int *wrflag, endpoint_t *who_s, vir_bytes *mem_s,
        endpoint_t *requestor)
{
  message m;
  int r;

  memset(&m, 0, sizeof(m));
  r = vmctl(&m, SELF, VMCTL_MEMREQ_GET);
  if(r >= 0) {
	*who = m.m_lsys_krn_sys_vmctl.target;
	*mem = m.m_lsys_krn_sys_vmctl.addr;
	*len = m.m_lsys_krn_sys_vmctl.length;
	*wrflag = m.m_lsys_krn_sys_vmctl.flags;
	*who_s = m.m_lsys_krn_sys_vmctl.ep2;
	*mem_s = m.m_lsys_krn_sys_vmctl.addr2;
	*requestor = m.m_lsys_krn_sys_vmctl.requestor;
  }
  return r;
}

int sys_vmctl_get_mapping(int index,
	phys_bytes *addr, phys_bytes *len, int *flags)
{
	message m;
	int r;

	memset(&m, 0, sizeof(m));
	m.m_lsys_krn_sys_vmctl.value = index;
	if ((r = vmctl(&m, SELF, VMCTL_KERN_PHYSMAP)) != OK)
		return r;

	*addr = m.m_lsys_krn_sys_vmctl.addr;
	*len = m.m_lsys_krn_sys_vmctl.length;
	*flags = m.m_lsys_krn_sys_vmctl.flags;
	return OK;
}

int sys_vmctl_reply_mapping(int index, vir_bytes addr)
{
	message m;

	memset(&m, 0, sizeof(m));
	m.m_lsys_krn_sys_vmctl.value = index;
	m.m_lsys_krn_sys_vmctl.addr = addr;
	return vmctl(&m, SELF, VMCTL_KERN_MAP_REPLY);
}
