#include <machine/asm.h>

IMPORT(remaining_invocations)
IMPORT(origstate)
IMPORT(newstate)

#if defined(__x86_64__)

#define JUNK 0xCC0FFEE0CC0FFEE0

/* Push all 16 general registers. The order in memory, from the lowest
 * address: r15 to r8, rdi, rsi, rbp, rsp, rbx, rdx, rcx, rax. test57.c
 * knows this order (REGS and ESP).
 */
#define PUSHALL \
	push %rax; push %rcx; push %rdx; push %rbx; push %rsp; \
	push %rbp; push %rsi; push %rdi; push %r8; push %r9; \
	push %r10; push %r11; push %r12; push %r13; push %r14; push %r15

/* The saved %rsp is not restored: the pops keep the stack balanced. */
#define POPALL \
	pop %r15; pop %r14; pop %r13; pop %r12; pop %r11; pop %r10; \
	pop %r9; pop %r8; pop %rdi; pop %rsi; pop %rbp; add $8, %rsp; \
	pop %rbx; pop %rdx; pop %rcx; pop %rax

#define COPY(dest, offset)	\
	lea	dest(%rip), %rbp	;	\
	mov	8*offset(%rsp), %rbx	;	\
	mov	%rbx, 8*offset(%rbp) ;

/* Copy the result of a PUSHALL to dest. */
#define COPYA(dest) \
	COPY(dest, 0); COPY(dest, 1); COPY(dest, 2); COPY(dest, 3); \
	COPY(dest, 4); COPY(dest, 5); COPY(dest, 6); COPY(dest, 7); \
	COPY(dest, 8); COPY(dest, 9); COPY(dest, 10); COPY(dest, 11); \
	COPY(dest, 12); COPY(dest, 13); COPY(dest, 14); COPY(dest, 15);

/* void check_context_loop() */
ENTRY(check_context_loop)
	/* Save original context so we can restore it. */
	PUSHALL

	/* Put different junk in each register, so that a corruption is
	 * likely to be found. %rsp must not change.
	 */
	movabs	$JUNK+1, %rax
	movabs	$JUNK+2, %rbx
	movabs	$JUNK+3, %rcx
	movabs	$JUNK+4, %rdx
	movabs	$JUNK+5, %rbp
	movabs	$JUNK+6, %rsi
	movabs	$JUNK+7, %rdi
	movabs	$JUNK+8, %r8
	movabs	$JUNK+9, %r9
	movabs	$JUNK+10, %r10
	movabs	$JUNK+11, %r11
	movabs	$JUNK+12, %r12
	movabs	$JUNK+13, %r13
	movabs	$JUNK+14, %r14
	movabs	$JUNK+15, %r15

	/* Save the junked state so we can compare it. */
	PUSHALL
cont:
	/* Check if we're done. */
	cmpl	$0, _C_LABEL(remaining_invocations)(%rip)
	jz	done

	/* We're not done. */

	/* Restart loop. */
	jmp	cont

done:
	/* Save the junked, but should be unmodified state
	 * so we can copy it.
	 */
	PUSHALL
	COPYA(_C_LABEL(newstate));
	POPALL

	/* copy and restore junked state */
	COPYA(_C_LABEL(origstate));
	POPALL

	/* restore original state and return */
	POPALL
	ret

#else /* !defined(__x86_64__) */

#define JUNK 0xCC0FFEE0

#define COPY(dest, offset)	\
	mov	$dest, %ebp		;	\
	mov	4*offset(%esp), %ebx	;	\
	mov	%ebx, 4*offset(%ebp) ;

/* Copy the result of a pusha to dest. */
#define COPYA(dest) \
	COPY(dest, 0); COPY(dest, 1); COPY(dest, 2); COPY(dest, 3); \
	COPY(dest, 4); COPY(dest, 5); COPY(dest, 6); COPY(dest, 7); 

/* void check_context_loop() */
ENTRY(check_context_loop)
	/* Save original context so we can restore it. */
	pusha

	/* Put some junk in the registers.
	 * We want to junk the state, and junk it differently per reg,
	 * so it's likelier corruption is actually detected. We can't
	 * touch %esp but we can verify that it doesn't change from its
	 * current value.
	 */
	mov	$JUNK+1, %eax
	mov	$JUNK+2, %ebx
	mov	$JUNK+3, %ecx
	mov	$JUNK+4, %edx
	mov	$JUNK+5, %ebp
	mov	$JUNK+6, %esi
	mov	$JUNK+7, %edi

	/* Save the junked state so we can compare it. */
	pusha
cont:
	/* Check if we're done. */
	cmpl	$0, (_C_LABEL(remaining_invocations))
	jz	done

	/* We're not done. */

	/* Restart loop. */
	jmp	cont

done:
	/* Save the junked, but should be unmodified state
	 * so we can copy it.
	 */
	pusha
	COPYA(_C_LABEL(newstate));
	popa

	/* copy and restore junked state */
	COPYA(_C_LABEL(origstate));
	popa

	/* restore original state and return */
	popa
	ret

#endif /* !defined(__x86_64__) */
