/* The kernel call that is implemented in this file:
 *	m_type: SYS_SIGSEND
 *
 * The parameters for this kernel call are:
 * 	m_sigcalls.endpt	# process to call signal handler
 *	m_sigcalls.sigctx	# pointer to sigcontext structure
 *
 */

#include "kernel/system.h"
#include <signal.h>
#include <stddef.h>
#include <string.h>

#if USE_SIGSEND

/*===========================================================================*
 *			      do_sigsend				     *
 *===========================================================================*/
int do_sigsend(struct proc * caller, message * m_ptr)
{
/* Handle sys_sigsend, POSIX-style signal handling. */

  struct sigmsg smsg;
  register struct proc *rp;
  struct sigframe_sigcontext fr, *frp;
  int proc_nr, r;
#if defined(__x86_64__)
  vir_bytes ext_addr;
#endif
#if defined(__i386__)
  reg_t new_fp;
#endif

  if (!isokendpt(m_ptr->m_sigcalls.endpt, &proc_nr)) return EINVAL;
  if (iskerneln(proc_nr)) return EPERM;
  rp = proc_addr(proc_nr);

  /* Get the sigmsg structure into our address space.  */
  if ((r = data_copy_vmcheck(caller, caller->p_endpoint,
		(vir_bytes)m_ptr->m_sigcalls.sigctx, KERNEL,
		(vir_bytes)&smsg, (phys_bytes) sizeof(struct sigmsg))) != OK)
	return r;

  /* A message that the process did not get yet (it is stopped, or it did not
   * run since the reply) goes to its memory first. The frame can cover the
   * buffer of that message: for example, a second frame after a sigreturn(2)
   * goes on the stack of sigreturn(), where the message for the reply of PM
   * is. If the kernel copied the message later, the message would change the
   * frame. The copy can fail with VMSUSPEND: then this call runs again, and
   * the message is not delivered yet.
   */
  if (rp->p_misc_flags & MF_DELIVERMSG) {
	if ((r = data_copy_vmcheck(caller, KERNEL,
			(vir_bytes)&rp->p_delivermsg, rp->p_endpoint,
			rp->p_delivermsg_vir, sizeof(message))) != OK)
		return r;
	rp->p_delivermsg.m_source = NONE;
	rp->p_misc_flags &= ~(MF_DELIVERMSG | MF_MSGFAILED);
	if (!(rp->p_misc_flags & MF_CONTEXT_SET))
		rp->p_reg.retreg = OK;

	/* A stop with RC_DELAY_REPLY waits for this delivery (see
	 * switch_to_user()).
	 */
	if ((rp->p_misc_flags & MF_SIG_DELAY) && !RTS_ISSET(rp, RTS_SENDING))
		sig_delay_done(rp);
  }

  /* A call that the process made when a different CPU stopped it did not
   * start (do_ipc()). The handler runs first: a SENDREC gets the reply
   * ESIGRESTART, and libc sends the request again after the handler
   * (_syscall()). A PARK ends with EINTR, as a park that a stop ends.
   */
  if (rp->p_misc_flags & MF_STOP_DEFER) {
	if (rp->p_defer.r1 == SENDREC) {
		int restart = ESIGRESTART;

		if ((r = data_copy_vmcheck(caller, KERNEL, (vir_bytes) &restart,
		    rp->p_endpoint, rp->p_defer.r3 + offsetof(message, m_type),
		    sizeof(restart))) != OK)
			return r;
		rp->p_reg.retreg = OK;
	} else
		rp->p_reg.retreg = EINTR;
	rp->p_misc_flags &= ~(MF_SC_DEFER | MF_STOP_DEFER);
  }

  /* WARNING: the following code may be run more than once even for a single
   * signal delivery. Do not change registers here. See the comment below.
   */

  /* Compute the user stack pointer where sigframe will start. Use the
   * alternate signal stack if PM gives one and the process does not run on
   * it already.
   */
  smsg.sm_stkptr = arch_get_sp(rp);
  if (smsg.sm_altstack_hi != 0 && (smsg.sm_stkptr <= smsg.sm_altstack_lo ||
      smsg.sm_stkptr > smsg.sm_altstack_hi))
	smsg.sm_stkptr = smsg.sm_altstack_hi & ~(vir_bytes) 15;
#if defined(__x86_64__)
  /* Do not use the red zone of the ABI below the stack pointer. The AVX part
   * of the FPU state goes first (see struct fpu_ext), then the frame. Align
   * the frame (see struct sigframe_sigcontext).
   */
  ext_addr = ((smsg.sm_stkptr - X86_64_RED_ZONE) & ~(vir_bytes) 63) -
	fpu_sigframe_ext_size();
  frp = (struct sigframe_sigcontext *) ((ext_addr & ~(vir_bytes) 15) -
	sizeof(struct sigframe_sigcontext));
  if (fpu_sigframe_ext_size() == 0)
	ext_addr = 0;
#else
  frp = (struct sigframe_sigcontext *) smsg.sm_stkptr - 1;
#endif

  /* Copy the registers to the sigcontext structure. */
  memset(&fr, 0, sizeof(fr));
  fr.sf_scp = &frp->sf_sc;

#if defined(__i386__)
  fr.sf_sc.sc_gs = rp->p_reg.gs;
  fr.sf_sc.sc_fs = rp->p_reg.fs;
  fr.sf_sc.sc_es = rp->p_reg.es;
  fr.sf_sc.sc_ds = rp->p_reg.ds;
  fr.sf_sc.sc_edi = rp->p_reg.di;
  fr.sf_sc.sc_esi = rp->p_reg.si;
  fr.sf_sc.sc_ebp = rp->p_reg.fp;
  fr.sf_sc.sc_ebx = rp->p_reg.bx;
  fr.sf_sc.sc_edx = rp->p_reg.dx;
  fr.sf_sc.sc_ecx = rp->p_reg.cx;
  fr.sf_sc.sc_eax = rp->p_reg.retreg;
  fr.sf_sc.sc_eip = rp->p_reg.pc;
  fr.sf_sc.sc_cs = rp->p_reg.cs;
  fr.sf_sc.sc_eflags = rp->p_reg.psw;
  fr.sf_sc.sc_esp = rp->p_reg.sp;
  fr.sf_sc.sc_ss = rp->p_reg.ss;
  fr.sf_fp = rp->p_reg.fp;
  fr.sf_signum = smsg.sm_signo;
  new_fp = (reg_t) &frp->sf_fp;
  fr.sf_scpcopy = fr.sf_scp;
  fr.sf_ra_sigreturn = smsg.sm_sigreturn;
  fr.sf_ra= rp->p_reg.pc;

  fr.sf_sc.trap_style = rp->p_seg.p_kern_trap_style;

  if (fr.sf_sc.trap_style == KTS_NONE) {
  	printf("do_sigsend: sigsend an unsaved process\n");
	return EINVAL;
  }

  if (proc_used_fpu(rp)) {
	/* save the FPU context before saving it to the sig context */
	save_fpu(rp);
	memcpy(&fr.sf_sc.sc_fpu_state, rp->p_seg.fpu_state, FPU_XFP_SIZE);
  }
#endif

#if defined(__x86_64__)
  fr.sf_sc.sc_rdi = rp->p_reg.di;
  fr.sf_sc.sc_rsi = rp->p_reg.si;
  fr.sf_sc.sc_rdx = rp->p_reg.dx;
  fr.sf_sc.sc_rcx = rp->p_reg.cx;
  fr.sf_sc.sc_r8 = rp->p_reg.r8;
  fr.sf_sc.sc_r9 = rp->p_reg.r9;
  fr.sf_sc.sc_r10 = rp->p_reg.r10;
  fr.sf_sc.sc_r11 = rp->p_reg.r11;
  fr.sf_sc.sc_r12 = rp->p_reg.r12;
  fr.sf_sc.sc_r13 = rp->p_reg.r13;
  fr.sf_sc.sc_r14 = rp->p_reg.r14;
  fr.sf_sc.sc_r15 = rp->p_reg.r15;
  fr.sf_sc.sc_rbp = rp->p_reg.fp;
  fr.sf_sc.sc_rbx = rp->p_reg.bx;
  fr.sf_sc.sc_rax = rp->p_reg.retreg;
  fr.sf_sc.sc_rip = rp->p_reg.pc;
  fr.sf_sc.sc_cs = rp->p_reg.cs;
  fr.sf_sc.sc_rflags = rp->p_reg.psw;
  fr.sf_sc.sc_rsp = rp->p_reg.sp;
  fr.sf_sc.sc_ss = rp->p_reg.ss;
  fr.sf_signum = smsg.sm_signo;
  fr.sf_scpcopy = fr.sf_scp;
  fr.sf_ra_sigreturn = smsg.sm_sigreturn;

  fr.sf_sc.trap_style = rp->p_seg.p_kern_trap_style;

  if (fr.sf_sc.trap_style == KTS_NONE) {
  	printf("do_sigsend: sigsend an unsaved process\n");
	return EINVAL;
  }

  if (proc_used_fpu(rp)) {
	/* save the FPU context before saving it to the sig context */
	save_fpu(rp);
	memcpy(&fr.sf_sc.sc_fpu_state, rp->p_seg.fpu_state, FPU_XFP_SIZE);
	if ((r = fpu_sigframe_ext_save(caller, rp, &fr.sf_sc.sc_fpu_state,
	    ext_addr)) != OK)
		return r;
  }
#endif

#if defined(__arm__)
  fr.sf_sc.sc_spsr = rp->p_reg.psr;
  fr.sf_sc.sc_r0 = rp->p_reg.retreg;
  fr.sf_sc.sc_r1 = rp->p_reg.r1;
  fr.sf_sc.sc_r2 = rp->p_reg.r2;
  fr.sf_sc.sc_r3 = rp->p_reg.r3;
  fr.sf_sc.sc_r4 = rp->p_reg.r4;
  fr.sf_sc.sc_r5 = rp->p_reg.r5;
  fr.sf_sc.sc_r6 = rp->p_reg.r6;
  fr.sf_sc.sc_r7 = rp->p_reg.r7;
  fr.sf_sc.sc_r8 = rp->p_reg.r8;
  fr.sf_sc.sc_r9 = rp->p_reg.r9;
  fr.sf_sc.sc_r10 = rp->p_reg.r10;
  fr.sf_sc.sc_r11 = rp->p_reg.fp;
  fr.sf_sc.sc_r12 = rp->p_reg.r12;
  fr.sf_sc.sc_usr_sp = rp->p_reg.sp;
  fr.sf_sc.sc_usr_lr = rp->p_reg.lr;
  fr.sf_sc.sc_svc_lr = 0;	/* ? */
  fr.sf_sc.sc_pc = rp->p_reg.pc;	/* R15 */
#endif

  /* Finish the sigcontext initialization. */
  fr.sf_sc.sc_mask = smsg.sm_mask;
  fr.sf_sc.sc_flags = rp->p_misc_flags & MF_FPU_INITIALIZED;
  fr.sf_sc.sc_magic = SC_MAGIC;

  /* Initialize the sigframe structure. */
  fpu_sigcontext(rp, &fr, &fr.sf_sc);

#if defined(__i386__) || defined(__x86_64__)
  /* A handler of SA_SIGINFO gets a siginfo_t. PM gives the origin of the
   * signal. For a fault, the kernel or VM recorded the code and the address
   * (cause_fault_sig).
   */
  if (smsg.sm_siginfo) {
	fr.sf_si.si_signo = smsg.sm_signo;
	fr.sf_si.si_code = smsg.sm_code;
	fr.sf_si.si_pid = smsg.sm_pid;
	fr.sf_si.si_uid = smsg.sm_uid;
	fr.sf_si.si_value.sival_ptr = (void *) smsg.sm_value;
	if (smsg.sm_code == SI_NOINFO && rp->p_fault.signo == smsg.sm_signo) {
		fr.sf_si.si_code = rp->p_fault.code;
		fr.sf_si.si_pid = 0;
		fr.sf_si.si_uid = 0;
		fr.sf_si.si_addr = (void *) rp->p_fault.addr;
	}
	fr.sf_code = (vir_bytes) &frp->sf_si;
  }
#endif

  /* Copy the sigframe structure to the user's stack. */
  if ((r = data_copy_vmcheck(caller, KERNEL, (vir_bytes)&fr,
		m_ptr->m_sigcalls.endpt, (vir_bytes)frp,
		(vir_bytes)sizeof(struct sigframe_sigcontext))) != OK)
      return r;

  /* WARNING: up to the statement above, the code may run multiple times, since
   * copying out the frame/context may fail with VMSUSPEND the first time. For
   * that reason, changes to process registers *MUST* be deferred until after
   * this last copy -- otherwise, these changes will be made several times,
   * possibly leading to corrupted process state.
   */

  /* The fault goes to this handler: forget it. */
  if (rp->p_fault.signo == smsg.sm_signo)
	rp->p_fault.signo = 0;

  /* Reset user registers to execute the signal handler. */
  rp->p_reg.sp = (reg_t) frp;
  rp->p_reg.pc = (reg_t) smsg.sm_sighandler;

#if defined(__i386__)
  rp->p_reg.fp = new_fp;
#elif defined(__x86_64__)
  /* The handler starts as after a call: its return address is at %rsp.
   * The arguments are in registers, so the return to the process must
   * restore all registers (a SYSCALL return restores only some).
   */
  rp->p_reg.sp = (reg_t) &frp->sf_ra_sigreturn;
  rp->p_reg.di = (reg_t) smsg.sm_signo;
  rp->p_reg.si = (reg_t) fr.sf_code;
  rp->p_reg.dx = (reg_t) fr.sf_scp;
  rp->p_seg.p_kern_trap_style = KTS_FULLCONTEXT;
  rp->p_misc_flags |= MF_CONTEXT_SET;
#elif defined(__arm__)
  /* use the ARM link register to set the return address from the signal
   * handler
   */
  rp->p_reg.lr = (reg_t) smsg.sm_sigreturn;
  if(rp->p_reg.lr & 1) { printf("sigsend: LSB LR makes no sense.\n"); }

  /* pass signal handler parameters in registers */
  rp->p_reg.retreg = (reg_t) smsg.sm_signo;
  rp->p_reg.r1 = 0;	/* sf_code */
  rp->p_reg.r2 = (reg_t) fr.sf_scp;
  rp->p_misc_flags |= MF_CONTEXT_SET;
#endif

  /* The signal handler gets a clean FPU. The FPU state of the process is in
   * the frame. The CPU of the process can still have that state in its FPU
   * (save_fpu() keeps it there): release the FPU, so that the first FPU
   * instruction of the handler loads the clean state. If the CPU kept the
   * FPU, the handler would use the old state, and a later restore_fpu()
   * would load the clean state in the middle of the code of the process,
   * because MF_FPU_INITIALIZED is clear.
   */
  rp->p_misc_flags &= ~MF_FPU_INITIALIZED;
  release_fpu(rp);

  /* The process must not run while its registers change: PM stopped it, or it
   * waits for the reply of PM.
   */
  if (proc_is_runnable(rp)) {
	printf("system: warning: sigsend a running process\n");
	printf("caller stack: ");
	proc_stacktrace(caller);
  }

  return OK;
}

#endif /* USE_SIGSEND */

