/*
 * The signal handler returns here: its return pops sf_ra_sigreturn, so
 * %rsp points to sf_scpcopy of struct sigframe_sigcontext. Call
 * sigreturn(sf_scpcopy) with an aligned stack. sigreturn does not return.
 */
#include <machine/asm.h>

IMPORT(sigreturn)
ENTRY(__sigreturn)
	movq	(%rsp), %rdi
	andq	$-16, %rsp
	call	PIC_PLT(_C_LABEL(sigreturn))
	hlt
