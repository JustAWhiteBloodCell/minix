/*
 * Signal handlers of FreeBSD programs (docs/freebsd-compat.md).
 *
 * For a signal that the program catches, the shim gives PM its own
 * handler, shim_sighandler(), with SA_SIGINFO. PM starts it with the
 * signal frame of MINIX: the signal number, the MINIX siginfo and the
 * MINIX sigcontext. shim_sighandler() makes the FreeBSD siginfo and
 * ucontext below it on the same stack and calls the handler of the
 * program. The handler returns, or calls sigreturn(2) with the ucontext
 * (as libthr does). Then the shim copies the registers of the ucontext
 * back into the MINIX sigcontext and gives it to PM_SIGRETURN.
 *
 * A ucontext that the shim makes has the address of the MINIX sigcontext
 * and a magic value in mc_spare. sigreturn(2) needs them.
 *
 * The shim reads and writes the memory of the program for some calls. If
 * the program gives a bad address, the shim gets SIGSEGV or SIGBUS, as
 * the program would. FreeBSD gives EFAULT for that. Thus the MINIX action
 * of SIGSEGV and SIGBUS is always shim_sighandler(). After a fault in the
 * text of the shim, it ends the call with EFAULT. After a different fault,
 * it starts the handler of the program, or does the default action.
 */
#include "shim.h"

#include <signal.h>
#include <sys/mman.h>
#include <minix/callnr.h>
#include <minix/com.h>

#define FBSD_NSIG		128

/* struct sigaction of FreeBSD. */
struct fbsd_sigaction {
	uint64_t handler;
	int32_t flags;
	uint32_t mask[4];
};

#define FBSD_SIG_DFL		0
#define FBSD_SIG_IGN		1

/* The sigaction flags have the same values on FreeBSD and MINIX. */
#define FBSD_SA_ONSTACK		0x0001
#define FBSD_SA_RESTART		0x0002
#define FBSD_SA_RESETHAND	0x0004
#define FBSD_SA_NOCLDSTOP	0x0008
#define FBSD_SA_NODEFER		0x0010
#define FBSD_SA_NOCLDWAIT	0x0020
#define FBSD_SA_SIGINFO		0x0040
#define FBSD_SA_KNOWN		0x007f

/* siginfo_t of FreeBSD (80 bytes). The names of the fields are not the
 * names of FreeBSD, which are macros for the MINIX siginfo_t.
 */
struct fbsd_siginfo {
	int32_t signo;
	int32_t err;
	int32_t code;
	int32_t pid;
	uint32_t uid;
	int32_t status;
	uint64_t addr;
	uint64_t value;
	uint64_t reason[5];
};

#define FBSD_SI_USER		0x10001
#define FBSD_SI_QUEUE		0x10002
#define FBSD_SI_TIMER		0x10003
#define FBSD_SI_ASYNCIO		0x10004
#define FBSD_SI_MESGQ		0x10005
#define FBSD_SI_KERNEL		0x10006
#define FBSD_SI_LWP		0x10007
#define FBSD_FPE_INTOVF		1
#define FBSD_FPE_INTDIV		2

/* mcontext_t of FreeBSD (800 bytes). */
struct fbsd_mcontext {
	uint64_t mc_onstack;
	uint64_t mc_rdi, mc_rsi, mc_rdx, mc_rcx, mc_r8, mc_r9, mc_rax, mc_rbx;
	uint64_t mc_rbp, mc_r10, mc_r11, mc_r12, mc_r13, mc_r14, mc_r15;
	uint32_t mc_trapno;
	uint16_t mc_fs, mc_gs;
	uint64_t mc_addr;
	uint32_t mc_flags;
	uint16_t mc_es, mc_ds;
	uint64_t mc_err, mc_rip, mc_cs, mc_rflags, mc_rsp, mc_ss;
	int64_t mc_len;
	int64_t mc_fpformat;
	int64_t mc_ownedfp;
	uint8_t mc_fpstate[512] __aligned(16);
	uint64_t mc_fsbase, mc_gsbase;
	uint64_t mc_xfpustate, mc_xfpustate_len;
	uint64_t mc_spare[4];
};

#define FBSD_MC_HASFPXSTATE	0x4
#define FBSD_MC_FPFMT_NODEV	0x10000
#define FBSD_MC_FPFMT_XMM	0x10002
#define FBSD_MC_FPOWNED_NONE	0x20002
#define FBSD_MC_FPOWNED_FPU	0x20001

/* ucontext_t of FreeBSD (880 bytes). */
struct fbsd_ucontext {
	uint32_t uc_sigmask[4];
	struct fbsd_mcontext uc_mcontext;
	uint64_t uc_link;
	uint64_t uc_stack[3];
	int32_t uc_flags;
	int32_t uc_spare[4];
};

/* struct sigframe of FreeBSD: the trampoline finds the handler at 0 and
 * the ucontext at 16.
 */
struct fbsd_sigframe {
	uint64_t sf_ahu;
	uint64_t sf_pad;
	struct fbsd_ucontext sf_uc __aligned(16);
	struct fbsd_siginfo sf_si;
};

/* The extended FPU state of a signal frame: an XSAVE area without its
 * FXSAVE part, as mc_xfpustate of FreeBSD points to it: the XSAVE header,
 * then the upper halves of the 16 YMM registers (the AVX component, at
 * its standard offset). The kernel puts the upper halves on the stack
 * below the MINIX signal frame and gives their address in the FXSAVE
 * image (struct fpu_ext). The handler starts with a clean FPU, thus the
 * shim must take the state from there and not from the registers. At
 * sigreturn, the shim copies the upper halves back, so that a change of
 * mc_xfpustate goes to the interrupted code, as on FreeBSD.
 */
#define XSAVE_HDR	64	/* the XSAVE header */
#define XSAVE_YMM_LEN	FPU_EXT_YMM_SIZE /* the AVX component */
#define XSAVE_X87_SSE_AVX 0x7	/* the components in XSTATE_BV */

struct shim_sigframe {
	struct fbsd_sigframe sf;
	uint8_t xarea[XSAVE_HDR + XSAVE_YMM_LEN] __aligned(64);
};

/* Give the AVX part of MINIX sigcontext 'sc', or NULL if it has none. */
static struct fpu_ext *
fpu_ext_of(struct sigcontext *sc)
{
	struct fpu_ext *fe;

	fe = (struct fpu_ext *) sc->sc_fpu_state.xfp_regs.fp_sw_reserved;
	if (fe->fe_magic != FPU_EXT_MAGIC || fe->fe_size != XSAVE_YMM_LEN ||
	    fe->fe_addr == 0)
		return NULL;
	return fe;
}

/* Fill in 'xarea' from the AVX part of 'sc', and point the mcontext to
 * it.
 */
static void
xstate_out(struct sigcontext *sc, uint8_t *xarea, struct fbsd_mcontext *mc)
{
	struct fpu_ext *fe;

	if ((fe = fpu_ext_of(sc)) == NULL)
		return;
	memset(xarea, 0, XSAVE_HDR);
	*(uint64_t *) xarea = XSAVE_X87_SSE_AVX;
	memcpy(xarea + XSAVE_HDR, (const void *) fe->fe_addr, XSAVE_YMM_LEN);
	mc->mc_flags |= FBSD_MC_HASFPXSTATE;
	mc->mc_xfpustate = (uint64_t) xarea;
	mc->mc_xfpustate_len = XSAVE_HDR + XSAVE_YMM_LEN;
}

/* Copy the upper halves of the YMM registers from mcontext 'mc' back to
 * the AVX part of 'sc'.
 */
static void
xstate_in(const struct fbsd_mcontext *mc, struct sigcontext *sc)
{
	struct fpu_ext *fe;

	if ((fe = fpu_ext_of(sc)) == NULL ||
	    !(mc->mc_flags & FBSD_MC_HASFPXSTATE) || mc->mc_xfpustate == 0 ||
	    mc->mc_xfpustate_len < XSAVE_HDR + XSAVE_YMM_LEN)
		return;
	memcpy((void *) fe->fe_addr,
	    (const uint8_t *) mc->mc_xfpustate + XSAVE_HDR, XSAVE_YMM_LEN);
}

/* The page with the signal trampoline: just below the region of the
 * shim.
 */
#define SIGPAGE		(FBSD_SHIM_BASE - 0x1000)

extern const char shim_sigcode[], shim_sigcode_end[];
void shim_sigjump(void *sf, int sig, void *si, void *uc, void *sigcode)
	__dead;

/* The magic value in mc_spare[1] of a ucontext of the shim. */
#define UC_MAGIC		0x6662736473686d55ULL

typedef char check_si[sizeof(struct fbsd_siginfo) == 80 ? 1 : -1];
typedef char check_mc[sizeof(struct fbsd_mcontext) == 800 ? 1 : -1];
typedef char check_uc[sizeof(struct fbsd_ucontext) == 880 ? 1 : -1];
typedef char check_sf[__builtin_offsetof(struct fbsd_sigframe, sf_uc) == 16 ?
    1 : -1];
typedef char check_fp[sizeof(((struct sigcontext *) 0)->sc_fpu_state) == 512 ?
    1 : -1];

/* The actions of the program. MINIX has actions only for the signals 1 to
 * FBSD_SIG_LAST_SAME; the others (for example SIGLIBRT, 33) are kept here
 * only.
 */
static struct fbsd_sigaction actions[FBSD_NSIG];

void shim_sighandler(int sig, siginfo_t *msi, struct sigcontext *scp);
void shim_sigret(void);
extern const char shim_fault_return[];
extern const char etext[];		/* the end of the text (ld) */

static int fault_ready;

static int sigpage_ready;

/* Map the signal page and copy the trampoline into it. */
static int
sigpage_map(void)
{
	struct shim_frame mf;
	int r;

	if (sigpage_ready)
		return 0;
	memset(&mf, 0, sizeof(mf));
	mf.rdi = SIGPAGE;
	mf.rsi = 0x1000;
	mf.rdx = PROT_READ | PROT_WRITE;
	mf.r10 = 0x1000 | 0x0002 | 0x0010 | 0x4000; /* ANON PRIVATE FIXED EXCL */
	mf.r8 = (uint64_t) -1;
	if ((r = sys_mmap(&mf)) != 0)
		return r;
	memcpy((void *) SIGPAGE, shim_sigcode, shim_sigcode_end - shim_sigcode);
	mf.rdi = SIGPAGE;
	mf.rsi = 0x1000;
	mf.rdx = PROT_READ | PROT_EXEC;
	if ((r = sys_mprotect(&mf)) != 0)
		return r;
	sigpage_ready = 1;
	return 0;
}

/* The start and the end of the trampoline, for kern.proc.sigtramp. */
void
shim_sigtramp(uint64_t *start, uint64_t *end)
{
	*start = SIGPAGE;
	*end = SIGPAGE + (shim_sigcode_end - shim_sigcode);
}

static void
sigset_in(const uint32_t *fset, sigset_t *mset)
{
	memset(mset, 0, sizeof(*mset));
	mset->__bits[0] = fset[0] & SIGSET_SAME;
}

static void
sigset_out(const sigset_t *mset, uint32_t *fset)
{
	memset(fset, 0, 4 * sizeof(uint32_t));
	fset[0] = mset->__bits[0] & SIGSET_SAME;
}

/* sigaction(int sig, const struct sigaction *act, struct sigaction *oact) */
int
sys_sigaction(struct shim_frame *f)
{
	const struct fbsd_sigaction *act = (const void *) f->rsi;
	struct fbsd_sigaction *oact = (void *) f->rdx;
	struct sigaction ma, moa;
	message m;
	uint64_t sig = f->rdi;
	int r;

	if (sig == 0 || sig >= FBSD_NSIG)
		return FBSD_EINVAL;
	if (act != NULL && (act->flags & ~FBSD_SA_KNOWN))
		return FBSD_EINVAL;
	if (oact != NULL)
		*oact = actions[sig];
	if (act == NULL)
		return 0;
	if (sig <= FBSD_SIG_LAST_SAME) {
		memset(&ma, 0, sizeof(ma));
		sigset_in(act->mask, &ma.sa_mask);
		ma.sa_flags = act->flags;
		/* SIGTHR is ignored by default; MINIX SIGPWR ends the
		 * process.
		 */
		if ((sig == SIGSEGV || sig == SIGBUS) &&
		    act->handler <= FBSD_SIG_IGN) {
			ma.sa_sigaction = (void (*)(int, siginfo_t *, void *))
			    shim_sighandler;
			ma.sa_flags = SA_SIGINFO;
		} else if (act->handler == FBSD_SIG_DFL)
			ma.sa_handler = sig == FBSD_SIGTHR ? SIG_IGN : SIG_DFL;
		else if (act->handler == FBSD_SIG_IGN)
			ma.sa_handler = SIG_IGN;
		else {
			if ((r = sigpage_map()) != 0)
				return r;
			ma.sa_sigaction = (void (*)(int, siginfo_t *, void *))
			    shim_sighandler;
			ma.sa_flags |= SA_SIGINFO;
		}
		memset(&m, 0, sizeof(m));
		m.m_lc_pm_sig.nr = (int) sig;
		m.m_lc_pm_sig.act = (vir_bytes) &ma;
		m.m_lc_pm_sig.oact = (vir_bytes) &moa;
		m.m_lc_pm_sig.ret = (vir_bytes) shim_sigret;
		if ((r = shim_call(PM_PROC_NR, PM_SIGACTION, &m,
		    &f->result)) != 0)
			return r;
	}
	actions[sig] = *act;
	f->result = 0;
	return 0;
}

static int
fbsd_si_code(int sig, int code)
{
	switch (code) {
	case SI_USER:		return FBSD_SI_USER;
	case SI_QUEUE:		return FBSD_SI_QUEUE;
	case SI_TIMER:		return FBSD_SI_TIMER;
	case SI_ASYNCIO:	return FBSD_SI_ASYNCIO;
	case SI_MESGQ:		return FBSD_SI_MESGQ;
	case SI_LWP:		return FBSD_SI_LWP;
	case SI_NOINFO:		return FBSD_SI_KERNEL;
	}
	if (sig == SIGFPE && code == FPE_INTDIV)
		return FBSD_FPE_INTDIV;
	if (sig == SIGFPE && code == FPE_INTOVF)
		return FBSD_FPE_INTOVF;
	return code;
}

static void
siginfo_out(int sig, const siginfo_t *msi, struct fbsd_siginfo *fsi)
{
	memset(fsi, 0, sizeof(*fsi));
	fsi->signo = sig;
	fsi->err = msi->si_errno;
	fsi->code = fbsd_si_code(sig, msi->si_code);
	switch (sig) {
	case SIGSEGV:
	case SIGBUS:
	case SIGILL:
	case SIGFPE:
	case SIGTRAP:
		fsi->addr = (uint64_t) msi->si_addr;
		break;
	case SIGCHLD:
		fsi->pid = msi->si_pid;
		fsi->uid = msi->si_uid;
		fsi->status = msi->si_status;
		break;
	default:
		if (msi->si_code <= 0) {
			fsi->pid = msi->si_pid;
			fsi->uid = msi->si_uid;
			fsi->value = (uint64_t) msi->si_value.sival_ptr;
		}
		break;
	}
}

static void
context_out(const struct sigcontext *sc, struct fbsd_ucontext *uc)
{
	struct fbsd_mcontext *mc = &uc->uc_mcontext;

	memset(uc, 0, sizeof(*uc));
	sigset_out(&sc->sc_mask, uc->uc_sigmask);
	mc->mc_onstack = sc->sc_onstack;
	mc->mc_rdi = sc->sc_rdi;
	mc->mc_rsi = sc->sc_rsi;
	mc->mc_rdx = sc->sc_rdx;
	mc->mc_rcx = sc->sc_rcx;
	mc->mc_r8 = sc->sc_r8;
	mc->mc_r9 = sc->sc_r9;
	mc->mc_rax = sc->sc_rax;
	mc->mc_rbx = sc->sc_rbx;
	mc->mc_rbp = sc->sc_rbp;
	mc->mc_r10 = sc->sc_r10;
	mc->mc_r11 = sc->sc_r11;
	mc->mc_r12 = sc->sc_r12;
	mc->mc_r13 = sc->sc_r13;
	mc->mc_r14 = sc->sc_r14;
	mc->mc_r15 = sc->sc_r15;
	mc->mc_trapno = sc->sc_trapno;
	mc->mc_err = sc->sc_err;
	mc->mc_rip = sc->sc_rip;
	mc->mc_cs = sc->sc_cs;
	mc->mc_rflags = sc->sc_rflags;
	mc->mc_rsp = sc->sc_rsp;
	mc->mc_ss = sc->sc_ss;
	mc->mc_len = sizeof(*mc);
	mc->mc_fpformat = FBSD_MC_FPFMT_XMM;
	mc->mc_ownedfp = FBSD_MC_FPOWNED_FPU;
	memcpy(mc->mc_fpstate, &sc->sc_fpu_state, sizeof(mc->mc_fpstate));
	mc->mc_spare[0] = (uint64_t) sc;
	mc->mc_spare[1] = UC_MAGIC;
}

/* Copy the registers that a program can change from the FreeBSD ucontext
 * into the MINIX sigcontext. The segment registers stay.
 */
static void
context_in(const struct fbsd_ucontext *uc, struct sigcontext *sc)
{
	const struct fbsd_mcontext *mc = &uc->uc_mcontext;
	uint8_t fe_words[sizeof(((struct xfp_save *) 0)->fp_sw_reserved)];

	sigset_in(uc->uc_sigmask, &sc->sc_mask);
	sc->sc_rdi = mc->mc_rdi;
	sc->sc_rsi = mc->mc_rsi;
	sc->sc_rdx = mc->mc_rdx;
	sc->sc_rcx = mc->mc_rcx;
	sc->sc_r8 = mc->mc_r8;
	sc->sc_r9 = mc->mc_r9;
	sc->sc_rax = mc->mc_rax;
	sc->sc_rbx = mc->mc_rbx;
	sc->sc_rbp = mc->mc_rbp;
	sc->sc_r10 = mc->mc_r10;
	sc->sc_r11 = mc->mc_r11;
	sc->sc_r12 = mc->mc_r12;
	sc->sc_r13 = mc->mc_r13;
	sc->sc_r14 = mc->mc_r14;
	sc->sc_r15 = mc->mc_r15;
	sc->sc_rip = mc->mc_rip;
	sc->sc_rsp = mc->mc_rsp;
	/* Only the arithmetic flags, the direction flag and the trap flag. */
	sc->sc_rflags = (sc->sc_rflags & ~0xcd5UL) | (mc->mc_rflags & 0xcd5UL);
	if (mc->mc_fpformat == FBSD_MC_FPFMT_XMM) {
		/* The words for software keep the AVX part of the kernel. */
		memcpy(fe_words, sc->sc_fpu_state.xfp_regs.fp_sw_reserved,
		    sizeof(fe_words));
		memcpy(&sc->sc_fpu_state, mc->mc_fpstate,
		    sizeof(sc->sc_fpu_state));
		memcpy(sc->sc_fpu_state.xfp_regs.fp_sw_reserved, fe_words,
		    sizeof(fe_words));
	}
	xstate_in(mc, sc);
}

static void __dead
minix_sigreturn(struct sigcontext *sc)
{
	static message m;	/* not on the stack: see sigreturn.c of libc */
	sigset_t all;
	message mm;
	uint64_t res;

	memset(&all, 0xff, sizeof(all));
	memset(&mm, 0, sizeof(mm));
	mm.m_lc_pm_sigset.how = SIG_SETMASK;
	mm.m_lc_pm_sigset.set = all;
	(void) shim_call(PM_PROC_NR, PM_SIGPROCMASK, &mm, &res);

	memset(&m, 0, sizeof(m));
	m.m_lc_pm_sigset.set = sc->sc_mask;
	m.m_lc_pm_sigset.ctx = (vir_bytes) sc;
	(void) shim_call(PM_PROC_NR, PM_SIGRETURN, &m, &res);
	shim_abort("sigreturn returned\n");
}

/* Set the MINIX action of 'sig' to 'handler' with 'flags', and the mask
 * of the handler to 'mask'.
 */
static int
minix_action(int sig, void *handler, int flags, const sigset_t *mask)
{
	struct sigaction ma, moa;
	message m;
	uint64_t res;

	memset(&ma, 0, sizeof(ma));
	ma.sa_sigaction = (void (*)(int, siginfo_t *, void *)) handler;
	ma.sa_flags = flags;
	if (mask != NULL)
		ma.sa_mask = *mask;
	memset(&m, 0, sizeof(m));
	m.m_lc_pm_sig.nr = sig;
	m.m_lc_pm_sig.act = (vir_bytes) &ma;
	m.m_lc_pm_sig.oact = (vir_bytes) &moa;
	m.m_lc_pm_sig.ret = (vir_bytes) shim_sigret;
	return shim_call(PM_PROC_NR, PM_SIGACTION, &m, &res);
}

/* Give SIGSEGV and SIGBUS to shim_sighandler(), once in each program. The
 * first call of the program does it: before it, the shim did not touch the
 * memory of the program.
 */
void
shim_fault_init(void)
{
	if (fault_ready)
		return;
	fault_ready = 1;
	(void) minix_action(SIGSEGV, shim_sighandler, SA_SIGINFO, NULL);
	(void) minix_action(SIGBUS, shim_sighandler, SA_SIGINFO, NULL);
}

/* Find the struct shim_frame of the innermost call above the stack pointer
 * 'sp': the mark of entry.S is below it. The stack of the shim is at most
 * some pages.
 */
#define FRAME_SEARCH	(64 * 1024)

static struct shim_frame *
fault_frame(uint64_t sp)
{
	const uint64_t *p, *end;

	p = (const uint64_t *) (sp & ~(uint64_t) 7);
	for (end = p + FRAME_SEARCH / 8; p < end; p++)
		if (p[0] == SHIM_FRAME_MARK && p[1] == (uint64_t) (p + 2))
			return (struct shim_frame *) (p + 2);
	return NULL;
}

/* SIGSEGV or SIGBUS. After a fault in the text of the shim, end the call
 * with EFAULT: continue at shim_fault_return of entry.S with the frame of
 * the call. If the program has no handler, do the default action: the
 * fault comes again with the MINIX action SIG_DFL, or the shim sends the
 * signal again. A signal from kill(2) to a program that ignores it has no
 * effect. Return only to start the handler of the program.
 */
static void
fault(int sig, const siginfo_t *msi, struct sigcontext *scp)
{
	struct shim_frame *f;
	struct shim_frame kf;
	uint64_t handler = actions[sig].handler;

	if (msi->si_code > 0 && (uint64_t) scp->sc_rip >= FBSD_SHIM_BASE &&
	    (uint64_t) scp->sc_rip < (uint64_t) etext &&
	    (f = fault_frame(scp->sc_rsp)) != NULL) {
		f->result = FBSD_EFAULT;
		f->rflags |= SHIM_RFLAGS_CF;
		scp->sc_rbp = (uint64_t) f;
		scp->sc_rsp = (uint64_t) f - 16;
		scp->sc_rip = (uint64_t) shim_fault_return;
		minix_sigreturn(scp);
	}
	if (handler > FBSD_SIG_IGN)
		return;
	if (handler == FBSD_SIG_IGN && msi->si_code <= 0)
		minix_sigreturn(scp);
	(void) minix_action(sig, SIG_DFL, 0, NULL);
	if (msi->si_code <= 0) {
		memset(&kf, 0, sizeof(kf));
		(void) sys_getpid(&kf);
		kf.rdi = kf.result;
		kf.rsi = (uint64_t) sig;
		(void) sys_kill(&kf);
	}
	minix_sigreturn(scp);
}

/* The MINIX handler of all signals that a FreeBSD program catches. It
 * makes the FreeBSD struct sigframe in its own stack frame and starts the
 * trampoline with %rsp there: the stack of the shim below it is not used
 * again. The trampoline calls the handler, and then sigreturn(2).
 */
void
shim_sighandler(int sig, siginfo_t *msi, struct sigcontext *scp)
{
	struct shim_sigframe ssf;
	struct fbsd_sigframe *sfp = &ssf.sf;
	struct fbsd_sigaction act;

	if (sig == SIGSEGV || sig == SIGBUS)
		fault(sig, msi, scp);
	act = actions[sig];
	if (act.flags & FBSD_SA_RESETHAND) {
		actions[sig].handler = FBSD_SIG_DFL;
		actions[sig].flags &= ~FBSD_SA_SIGINFO;
	}
	siginfo_out(sig, msi, &sfp->sf_si);
	context_out(scp, &sfp->sf_uc);
	if (act.handler <= FBSD_SIG_IGN) {
		/* The action changed after the signal came. */
		minix_sigreturn(scp);
	}
	xstate_out(scp, ssf.xarea, &sfp->sf_uc.uc_mcontext);
	sfp->sf_ahu = act.handler;
	sfp->sf_pad = 0;
	/* The trampoline starts with %rsp at the frame: the extended state
	 * is above it and stays.
	 */
	shim_sigjump(sfp, sig, (act.flags & FBSD_SA_SIGINFO) ?
	    (void *) &sfp->sf_si : (void *) (uint64_t) sfp->sf_si.code,
	    &sfp->sf_uc, (void *) SIGPAGE);
}

/* Set the signal mask of the thread: SIG_SETMASK, SIG_BLOCK or
 * SIG_UNBLOCK with 'set', or only get it with set NULL. Return the old
 * mask in 'old' if it is not NULL.
 */
static int
mask_call(int how, const uint32_t *set, uint32_t *old)
{
	struct shim_frame mf;

	memset(&mf, 0, sizeof(mf));
	mf.rdi = (uint64_t) how;
	mf.rsi = (uint64_t) set;
	mf.rdx = (uint64_t) old;
	return sys_sigprocmask(&mf);
}

/* Make a FreeBSD ucontext from the frame of the call: the program goes on
 * after the call, with 0 in %rax.
 */
static int
frame_out(const struct shim_frame *f, struct fbsd_ucontext *uc)
{
	struct fbsd_mcontext *mc = &uc->uc_mcontext;
	int r;

	memset(uc, 0, sizeof(*uc));
	if ((r = mask_call(SIG_BLOCK, NULL, uc->uc_sigmask)) != 0)
		return r;
	mc->mc_rdi = f->rdi;
	mc->mc_rsi = f->rsi;
	mc->mc_rdx = f->rdx;
	mc->mc_r8 = f->r8;
	mc->mc_r9 = f->r9;
	mc->mc_r10 = f->r10;
	mc->mc_rax = 0;
	mc->mc_rbx = f->rbx;
	mc->mc_rbp = f->rbp;
	mc->mc_r12 = f->r12;
	mc->mc_r13 = f->r13;
	mc->mc_r14 = f->r14;
	mc->mc_r15 = f->r15;
	mc->mc_rip = f->rip;
	mc->mc_rcx = f->rip;
	mc->mc_r11 = f->rflags;
	mc->mc_rflags = f->rflags & ~(uint64_t) SHIM_RFLAGS_CF;
	mc->mc_rsp = f->usp;
	mc->mc_len = sizeof(*mc);
	mc->mc_fpformat = FBSD_MC_FPFMT_XMM;
	mc->mc_ownedfp = FBSD_MC_FPOWNED_FPU;
	__asm__ volatile("fxsave64 %0" : "=m" (mc->mc_fpstate));
	return 0;
}

/* Load the FreeBSD ucontext 'uc' into the frame: the shim returns into
 * it. %rcx and %r11 do not come back (the return uses them).
 */
static int
frame_in(struct shim_frame *f, const struct fbsd_ucontext *uc)
{
	const struct fbsd_mcontext *mc = &uc->uc_mcontext;
	int r;

	if (mc->mc_len != sizeof(*mc))
		return FBSD_EINVAL;
	if ((r = mask_call(SIG_SETMASK, uc->uc_sigmask, NULL)) != 0)
		return r;
	f->rdi = mc->mc_rdi;
	f->rsi = mc->mc_rsi;
	f->r8 = mc->mc_r8;
	f->r9 = mc->mc_r9;
	f->r10 = mc->mc_r10;
	f->rbx = mc->mc_rbx;
	f->rbp = mc->mc_rbp;
	f->r12 = mc->mc_r12;
	f->r13 = mc->mc_r13;
	f->r14 = mc->mc_r14;
	f->r15 = mc->mc_r15;
	f->rip = mc->mc_rip;
	f->usp = mc->mc_rsp;
	f->rflags = (f->rflags & ~0xcd5UL) | (mc->mc_rflags & 0xcd5UL);
	if (mc->mc_fpformat == FBSD_MC_FPFMT_XMM)
		__asm__ volatile("fxrstor64 %0" : : "m" (mc->mc_fpstate));
	/* The result registers: shim_syscall() keeps rdx (result2) and
	 * returns %rax (result) without the carry flag.
	 */
	f->result = mc->mc_rax;
	f->result2 = mc->mc_rdx;
	return 0;
}

/* sigreturn(const ucontext_t *scp). A ucontext of the shim handler goes
 * back to the MINIX signal frame; another one (from getcontext) is loaded
 * into the frame of the call.
 */
int
sys_sigreturn(struct shim_frame *f)
{
	const struct fbsd_ucontext *uc = (const void *) f->rdi;
	struct sigcontext *sc;

	if (uc->uc_mcontext.mc_spare[1] != UC_MAGIC)
		return frame_in(f, uc);
	sc = (struct sigcontext *) uc->uc_mcontext.mc_spare[0];
	context_in(uc, sc);
	minix_sigreturn(sc);
}

/* getcontext(ucontext_t *ucp) */
int
sys_getcontext(struct shim_frame *f)
{
	return frame_out(f, (struct fbsd_ucontext *) f->rdi);
}

/* setcontext(const ucontext_t *ucp) */
int
sys_setcontext(struct shim_frame *f)
{
	return frame_in(f, (const struct fbsd_ucontext *) f->rdi);
}

/* swapcontext(ucontext_t *oucp, const ucontext_t *ucp) */
int
sys_swapcontext(struct shim_frame *f)
{
	const struct fbsd_ucontext *ucp = (const void *) f->rsi;
	int r;

	if ((r = frame_out(f, (struct fbsd_ucontext *) f->rdi)) != 0)
		return r;
	return frame_in(f, ucp);
}

/* sigaltstack(const stack_t *ss, stack_t *oss). stack_t and the flags
 * have the same layout and values on FreeBSD and MINIX.
 */
int
sys_sigaltstack(struct shim_frame *f)
{
	const stack_t *ss = (const stack_t *) f->rdi;
	stack_t *oss = (stack_t *) f->rsi;
	message m;
	int here, r;

	memset(&m, 0, sizeof(m));
	if (ss != NULL) {
		m.m_lc_pm_sigaltstack.set = 1;
		m.m_lc_pm_sigaltstack.sp = (vir_bytes) ss->ss_sp;
		m.m_lc_pm_sigaltstack.size = ss->ss_size;
		m.m_lc_pm_sigaltstack.flags = ss->ss_flags;
	}
	m.m_lc_pm_sigaltstack.cursp = (vir_bytes) &here;
	if ((r = shim_call(PM_PROC_NR, PM_SIGALTSTACK, &m, &f->result)) != 0)
		return r;
	if (oss != NULL) {
		oss->ss_sp = (void *) m.m_lc_pm_sigaltstack.sp;
		oss->ss_size = m.m_lc_pm_sigaltstack.size;
		oss->ss_flags = m.m_lc_pm_sigaltstack.flags;
	}
	f->result = 0;
	return 0;
}
