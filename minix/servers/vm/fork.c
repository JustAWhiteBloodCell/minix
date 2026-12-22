
#define _SYSTEM 1

#include <minix/callnr.h>
#include <minix/com.h>
#include <minix/config.h>
#include <minix/const.h>
#include <minix/ds.h>
#include <minix/endpoint.h>
#include <minix/minlib.h>
#include <minix/type.h>
#include <minix/ipc.h>
#include <minix/sysutil.h>
#include <minix/syslib.h>
#include <minix/debug.h>
#include <minix/bitmap.h>

#include <string.h>
#include <errno.h>
#include <assert.h>

#include "glo.h"
#include "vm.h"
#include "proto.h"
#include "util.h"
#include "sanitycheck.h"
#include "region.h"
#include "vmthread.h"

/*===========================================================================*
 *				do_fork					     *
 *===========================================================================*/
int do_fork(message *msg)
{
  int r, proc, childproc;
  struct vmproc *vmp, *vmc;
  pt_t origpt;
  vir_bytes msgaddr;

  SANITYCHECK(SCL_FUNCTIONS);

  if(vm_isokendpt(msg->VMF_ENDPOINT, &proc) != OK) {
	printf("VM: bogus endpoint VM_FORK %d\n", msg->VMF_ENDPOINT);
  SANITYCHECK(SCL_FUNCTIONS);
	return EINVAL;
  }

  childproc = msg->VMF_SLOTNO;
  if(childproc < 0 || childproc >= NR_PROCS) {
	printf("VM: bogus slotno VM_FORK %d\n", msg->VMF_SLOTNO);
  SANITYCHECK(SCL_FUNCTIONS);
	return EINVAL;
  }

  /* A thread forks the address space of its process. The kernel copies the
   * registers of the thread itself (VMF_ENDPOINT).
   */
  vmp = vm_space(&vmproc[proc]);	/* parent */
  vmc = &vmproc[childproc];	/* child */
  alloc_set_user(vm_is_user(&vmproc[proc]));	/* the child is like the parent */
  assert(vmc->vm_slot == childproc);

  /* The child is basically a copy of the parent. */
  origpt = vmc->vm_pt;
  *vmc = *vmp;
  vmc->vm_slot = childproc;
  region_init(&vmc->vm_regions_avl);
  vmc->vm_endpoint = NONE;	/* In case someone tries to use it. */
  vmc->vm_pt = origpt;

#if VMSTATS
  vmc->vm_bytecopies = 0;
#endif

  if(pt_new(&vmc->vm_pt) != OK) {
	return ENOMEM;
  }

  SANITYCHECK(SCL_DETAIL);

  if(map_proc_copy(vmc, vmp) != OK) {
	printf("VM: fork: map_proc_copy failed\n");
	pt_free(&vmc->vm_pt);
	return(ENOMEM);
  }

  /* Only inherit these flags. */
  vmc->vm_flags &= VMF_INUSE;
  vmc->vm_threads = 0;

  /* Deal with ACLs. */
  acl_fork(vmc);

  /* Tell kernel about the (now successful) FORK. */
  if((r=sys_fork(msg->VMF_ENDPOINT, childproc,
	&vmc->vm_endpoint, PFF_VMINHIBIT, &msgaddr)) != OK) {
        panic("do_fork can't sys_fork: %d", r);
  }

  if((r=pt_bind(&vmc->vm_pt, vmc)) != OK)
	panic("fork can't pt_bind: %d", r);

  {
	vir_bytes vir;
	/* making these messages writable is an optimisation
	 * and its return value needn't be checked.
	 */
	vir = msgaddr;
	if (handle_memory_once(vmc, vir, sizeof(message), 1) != OK)
	    panic("do_fork: handle_memory for child failed\n");
	vir = msgaddr;
	if (handle_memory_once(vmp, vir, sizeof(message), 1) != OK)
	    panic("do_fork: handle_memory for parent failed\n");
  }

  /* Inform caller of new child endpoint. */
  msg->VMF_CHILD_ENDPOINT = vmc->vm_endpoint;

  SANITYCHECK(SCL_FUNCTIONS);
  return OK;
}


/*===========================================================================*
 *				do_thread				     *
 *===========================================================================*/
int do_thread(message *msg)
{
/* Make a thread: a new slot that uses the address space of the process of
 * the caller (VMF_ENDPOINT). The kernel copies the registers of the caller;
 * PM sets the entry point and the stack of the thread after this call.
 */
  int r, proc, childproc;
  struct vmproc *leader, *vmc;
  pt_t origpt;
  vir_bytes msgaddr;

  SANITYCHECK(SCL_FUNCTIONS);

  if(vm_isokendpt(msg->VMF_ENDPOINT, &proc) != OK) {
	printf("VM: bogus endpoint VM_THREAD %d\n", msg->VMF_ENDPOINT);
	return EINVAL;
  }

  childproc = msg->VMF_SLOTNO;
  if(childproc < 0 || childproc >= NR_PROCS ||
	(vmproc[childproc].vm_flags & VMF_INUSE)) {
	printf("VM: bogus slotno VM_THREAD %d\n", msg->VMF_SLOTNO);
	return EINVAL;
  }

  leader = vm_space(&vmproc[proc]);
  vmc = &vmproc[childproc];
  assert(vmc->vm_slot == childproc);

  /* The new slot has no regions and no page table of its own. */
  origpt = vmc->vm_pt;
  *vmc = *leader;
  vmc->vm_slot = childproc;
  region_init(&vmc->vm_regions_avl);
  vmc->vm_region_top = 0;
  vmc->vm_endpoint = NONE;	/* In case someone tries to use it. */
  vmc->vm_pt = origpt;
  vmc->vm_flags = VMF_INUSE | VMF_THREAD;
  vmc->vm_leader = leader->vm_slot;
  vmc->vm_threads = 0;
  vmc->vm_total = vmc->vm_total_max = 0;
  vmc->vm_minor_page_fault = vmc->vm_major_page_fault = 0;
#if VMSTATS
  vmc->vm_bytecopies = 0;
#endif

  acl_thread(vmc);

  /* The kernel gives a thread of a system process a copy of the
   * privileges of the process (PFF_THREAD). That fails when the table of
   * privilege structures is full.
   */
  if((r=sys_fork(msg->VMF_ENDPOINT, childproc,
	&vmc->vm_endpoint, PFF_VMINHIBIT | PFF_THREAD, &msgaddr)) != OK) {
	vmc->vm_flags = 0;
	return r == ENOSPC ? EAGAIN : r;
  }

  /* Load the page table of the leader for the new slot. */
  if((r=pt_bind(&leader->vm_pt, vmc)) != OK)
	panic("do_thread can't pt_bind: %d", r);

  leader->vm_threads++;

  if (leader->vm_endpoint == VM_PROC_NR) {
	/* VM has all its pages. */
	vm_thread_made(vmc->vm_endpoint);
  } else if (handle_memory_once(leader, msgaddr, sizeof(message), 1) != OK)
	panic("do_thread: handle_memory failed\n");

  msg->VMF_CHILD_ENDPOINT = vmc->vm_endpoint;

  SANITYCHECK(SCL_FUNCTIONS);
  return OK;
}
