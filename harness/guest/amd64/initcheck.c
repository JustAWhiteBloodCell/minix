/*
 * A boot check of the amd64 system servers. The harness boots the kernel
 * with the real boot modules, but with this program as the init module. VM
 * starts the program as process 1 when PM, VFS, the drivers and the root
 * file system on the boot RAM disk are ready.
 *
 * On amd64, the user stack, the kernel information page and the kernel
 * IPC routines are above 4 GB. A message field or a variable of 32 bits
 * that holds one of these addresses truncates it. The checks find such
 * truncations:
 *
 *  - the kernel information page: its address must be above 4 GB, and the
 *    magic number must be correct (MINIX_KERNINFO gives a 64-bit address);
 *  - the stack and ps_strings that exec gives: the stack must be above
 *    4 GB, and ps_strings must point to the arguments (VFS_PM_EXEC_REPLY
 *    and SYS_EXEC give 64-bit addresses);
 *  - page faults above 4 GB: the stack grows by a large amount (VM_PAGEFAULT
 *    gives a 64-bit fault address);
 *  - a write from a stack buffer to the console (VFS and TTY copy with grants
 *    of an address above 4 GB);
 *  - fork, exec and wait: a child runs "/bin/sh -c 'exit 7'" (the shell
 *    reads its arguments through ps_strings);
 *  - signals: a handler gets its arguments in registers, runs with an
 *    aligned stack below the red zone, and the interrupted code continues
 *    with its registers and its FPU state after the handler returns;
 *  - machine contexts: setcontext restores the FPU state (the rounding
 *    mode in MXCSR) that getcontext saved;
 *  - ptrace: a parent stops a traced child, reads its program counter and
 *    sets a register of the child (T_GETUSER and T_SETUSER);
 *  - core dumps: the register note of a core file has the format of
 *    gregset_t, with the registers of the process at the fault;
 *  - wait status: the status of a child that exits with a value above 127,
 *    or that dumps core, has no other bits set;
 *  - setjmp, sigsetjmp and swapcontext: these assembly functions call C
 *    functions of libc (sigprocmask, getcontext). The stack must be aligned
 *    to 16 bytes at each call, because the compiler uses aligned SSE
 *    stores in the C functions;
 *  - memory exhaustion: a child maps physically contiguous memory until no
 *    free range is left. VM must refuse the mapping and continue to work
 *    (the page allocator must keep its "no memory" value through each
 *    assignment).
 *
 * The program also prints the cycles of one SENDREC round trip to PM
 * (getpid), for the IPC benchmark of D9 in docs/amd64.md.
 *
 * The program writes "PASS" or "FAIL" lines and "initcheck: done" on the
 * console, then powers off the system.
 */
#include <sys/types.h>
#include <sys/exec.h>
#include <sys/reboot.h>
#include <sys/wait.h>
#include <sys/mman.h>
#include <setjmp.h>
#include <minix/type.h>
#include <minix/param.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/time.h>
#include <ucontext.h>
#include <stddef.h>
#include <sys/ptrace.h>
#include <machine/stackframe.h>
#include <sys/elf_core.h>
#include <sys/exec_elf.h>
#include <stdlib.h>
#include <lib.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define ABOVE_4GB(p)	((uintptr_t)(p) >= ((uintptr_t)1 << 32))

/* The amount of stack that the page fault check uses. */
#define STACK_GROWTH	(512 * 1024)

extern struct ps_strings *__ps_strings;

static int failures;

static void check(const char *title, int ok)
{
	printf("%s  %s\n", ok ? "PASS" : "FAIL", title);
	fflush(stdout);
	failures += !ok;
}

static void check_kerninfo(void)
{
	struct minix_kerninfo *ki = get_minix_kerninfo();

	printf("kerninfo at %p\n", (void *)ki);
	check("the kernel information page is above 4 GB", ABOVE_4GB(ki));
	check("the kernel information page has the magic number",
	    ki->kerninfo_magic == KERNINFO_MAGIC);
}

static void check_exec_stack(int argc, char **argv)
{
	int local;

	printf("stack at %p, ps_strings at %p\n", (void *)&local,
	    (void *)__ps_strings);
	check("the stack is above 4 GB", ABOVE_4GB(&local));
	check("ps_strings points to the arguments",
	    __ps_strings != NULL && ABOVE_4GB(__ps_strings) &&
	    __ps_strings->ps_argvstr == argv &&
	    (int)__ps_strings->ps_nargvstr == argc);
}

/* Use STACK_GROWTH bytes of new stack. Each new page causes a page fault. */
static int __noinline grow_stack(void)
{
	volatile char buf[STACK_GROWTH];
	size_t i;
	int sum = 0;

	for (i = 0; i < sizeof(buf); i += 4096)
		buf[i] = (char)i;
	for (i = 0; i < sizeof(buf); i += 4096)
		sum += (buf[i] == (char)i);
	return sum == (int)(sizeof(buf) / 4096);
}

static void check_console_write(void)
{
	char buf[64];
	int n;

	n = snprintf(buf, sizeof(buf), "initcheck: write from %p\n",
	    (void *)buf);
	check("a write from the stack to the console",
	    write(STDOUT_FILENO, buf, n) == n);
}

static inline uint64_t rdtsc(void)
{
	uint32_t lo, hi;

	__asm__ __volatile__("rdtsc" : "=a" (lo), "=d" (hi));
	return ((uint64_t)hi << 32) | lo;
}

/* Print the median cycles of one getpid() call, of 5 runs of 10000 calls. */
static void bench_getpid(void)
{
	uint64_t runs[5], t, tmp;
	int i, j;

	for (i = 0; i < 5; i++) {
		t = rdtsc();
		for (j = 0; j < 10000; j++)
			(void)getpid();
		runs[i] = (rdtsc() - t) / 10000;
	}
	for (i = 0; i < 5; i++)
		for (j = i + 1; j < 5; j++)
			if (runs[j] < runs[i]) {
				tmp = runs[i]; runs[i] = runs[j]; runs[j] = tmp;
			}
	printf("bench: getpid round trip %llu cycles\n",
	    (unsigned long long)runs[2]);
}

static volatile int handler_signo;
static volatile uintptr_t handler_rsp;
static volatile int handler_scp_ok;
static volatile double handler_fpu;

static void handler(int signo, int code, struct sigcontext *scp)
{
	handler_signo = signo;
	/* %rbp + 16 is %rsp + 8 at the start of the handler. */
	handler_rsp = (uintptr_t)__builtin_frame_address(0) + 16;
	handler_scp_ok = scp != NULL && scp->sc_magic == SC_MAGIC;
	(void)code;
	/* Use the FPU: the interrupted code must keep its FPU state. */
	handler_fpu = handler_fpu * 3.0 + 1.0;
}

/* A signal that a kill() call to PM causes, at the return of the call. */
static void check_signal_call(void)
{
	struct sigaction sa;
	volatile double x = 1.5;

	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = (void (*)(int))handler;
	check("sigaction", sigaction(SIGUSR1, &sa, NULL) == 0 &&
	    sigaction(SIGALRM, &sa, NULL) == 0);

	handler_signo = 0;
	check("kill", kill(getpid(), SIGUSR1) == 0);
	check("the handler gets the signal number in %rdi",
	    handler_signo == SIGUSR1);
	check("the handler gets the sigcontext in %rdx", handler_scp_ok);
	check("the stack is aligned in the handler (%rsp + 8 = 0 mod 16)",
	    (handler_rsp & 15) == 0);
	check("the FPU state stays after the handler", x == 1.5);
}

/*
 * A signal that interrupts a loop at a clock interrupt. The loop has
 * values in r8 to r15 and in its red zone (the 128 bytes below %rsp). All
 * must be the same after the handler.
 */
static void check_signal_interrupt(void)
{
	struct itimerval it;
	const uint64_t pat = 0x5a5aa5a51234abcdULL;
	register uint64_t r8 __asm__("r8") = 8, r9 __asm__("r9") = 9;
	register uint64_t r10 __asm__("r10") = 10, r11 __asm__("r11") = 11;
	register uint64_t r12 __asm__("r12") = 12, r13 __asm__("r13") = 13;
	register uint64_t r14 __asm__("r14") = 14, r15 __asm__("r15") = 15;
	uint64_t top, bottom;

	memset(&it, 0, sizeof(it));
	it.it_value.tv_usec = 20000;
	handler_signo = 0;
	check("setitimer", setitimer(ITIMER_REAL, &it, NULL) == 0);

	/* The loop moves %rsp down by 128 bytes first: the red zone of the
	 * compiler stays above it.
	 */
	__asm__ __volatile__(
	    "subq $128, %%rsp\n\t"
	    "movq %[pat], -8(%%rsp)\n\t"
	    "movq %[pat], -128(%%rsp)\n"
	    "1:\tcmpl $0, %[flag]\n\t"
	    "je 1b\n\t"
	    "movq -8(%%rsp), %[top]\n\t"
	    "movq -128(%%rsp), %[bottom]\n\t"
	    "addq $128, %%rsp"
	    : [top] "=&r" (top), [bottom] "=&r" (bottom),
	      "+r" (r8), "+r" (r9), "+r" (r10), "+r" (r11),
	      "+r" (r12), "+r" (r13), "+r" (r14), "+r" (r15)
	    : [pat] "r" (pat), [flag] "m" (handler_signo)
	    : "memory", "cc");

	check("the clock signal comes", handler_signo == SIGALRM);
	check("r8 to r15 keep their values after the handler",
	    r8 == 8 && r9 == 9 && r10 == 10 && r11 == 11 && r12 == 12 &&
	    r13 == 13 && r14 == 14 && r15 == 15);
	check("the red zone keeps its data after the handler",
	    top == pat && bottom == pat);
}

#define MXCSR_RC_MASK	0x6000	/* the rounding control of MXCSR */
#define MXCSR_RC_UP	0x4000	/* round up */

static uint32_t get_mxcsr(void)
{
	uint32_t v;

	__asm__ __volatile__("stmxcsr %0" : "=m" (v));
	return v;
}

static void set_mxcsr_rc(uint32_t rc)
{
	uint32_t v = (get_mxcsr() & ~MXCSR_RC_MASK) | rc;

	__asm__ __volatile__("ldmxcsr %0" : : "m" (v));
}

static void check_mcontext(void)
{
	ucontext_t uc;
	volatile int resumed = 0;
	uint32_t rc;
	int r;

	/* uc_flags selects the state that getcontext saves: all of it. */
	memset(&uc, 0, sizeof(uc));
	set_mxcsr_rc(MXCSR_RC_UP);
	r = getcontext(&uc);
	if (!resumed) {
		check("getcontext", r == 0);
		resumed = 1;
		set_mxcsr_rc(0);
		setcontext(&uc);
		check("setcontext returns only on an error", 0);
	}
	rc = get_mxcsr() & MXCSR_RC_MASK;
	set_mxcsr_rc(0);
	check("setcontext restores the FPU state of getcontext",
	    rc == MXCSR_RC_UP);
}

/*
 * The child waits in a loop until %r12 is not zero, and exits with the value
 * of %r12. Only the parent can change %r12, with T_SETUSER.
 */
static void __dead ptrace_child(int fd)
{
	register uint64_t r12 __asm__("r12") = 0;

	ptrace(T_OK, 0, NULL, 0);
	(void)write(fd, "x", 1);
	__asm__ __volatile__("1:\ttestq %0, %0\n\tjz 1b" : "+r" (r12));
	_exit((int)(r12 & 0xff));
}

static void check_ptrace(void)
{
	int fds[2], status = 0;
	pid_t pid;
	long pc;
	char c;

	if (pipe(fds) != 0) {
		check("pipe", 0);
		return;
	}
	pid = fork();
	if (pid == 0)
		ptrace_child(fds[1]);
	check("fork a child to trace", pid > 0);
	if (pid <= 0)
		return;
	check("the child is traced", read(fds[0], &c, 1) == 1);
	close(fds[0]);
	close(fds[1]);

	kill(pid, SIGSTOP);
	check("the traced child stops",
	    waitpid(pid, &status, 0) == pid && WIFSTOPPED(status));

	pc = ptrace(T_GETUSER, pid,
	    (void *)offsetof(struct stackframe_s, pc), 0);
	printf("child pc 0x%lx\n", pc);
	check("T_GETUSER gives the program counter of the child",
	    pc > 0x400000 && pc < 0x1000000);
	check("T_SETUSER sets %r12 of the child",
	    ptrace(T_SETUSER, pid,
	    (void *)offsetof(struct stackframe_s, r12), 42) == 0);
	check("T_RESUME", ptrace(T_RESUME, pid, NULL, 0) == 0);
	check("the child exits with the value of %r12",
	    waitpid(pid, &status, 0) == pid && WIFEXITED(status) &&
	    WEXITSTATUS(status) == 42);
	if (!WIFEXITED(status))
		kill(pid, SIGKILL);
}

#define CORE_R13	0x1122334455667788ULL

/* Read the register note of a core file into gregs. Return 0 on success. */
static int read_core_gregs(const char *path, gregset_t *gregs, size_t *size)
{
	static char buf[64 * 1024];
	Elf64_Ehdr *eh = (Elf64_Ehdr *)buf;
	Elf64_Phdr *ph;
	Elf64_Nhdr *nh;
	size_t off, end, len;
	ssize_t n;
	int fd, i;

	if ((fd = open(path, O_RDONLY)) < 0)
		return -1;
	n = read(fd, buf, sizeof(buf));
	close(fd);
	if (n < (ssize_t)sizeof(*eh) || memcmp(eh->e_ident, ELFMAG, SELFMAG) != 0 ||
	    eh->e_ident[EI_CLASS] != ELFCLASS64)
		return -1;
	for (i = 0; i < eh->e_phnum; i++) {
		ph = (Elf64_Phdr *)(buf + eh->e_phoff + i * eh->e_phentsize);
		if ((char *)(ph + 1) > buf + n || ph->p_type != PT_NOTE)
			continue;
		end = ph->p_offset + ph->p_filesz;
		if (end > (size_t)n)
			return -1;
		for (off = ph->p_offset; off + sizeof(*nh) <= end; ) {
			nh = (Elf64_Nhdr *)(buf + off);
			off += sizeof(*nh) + ((nh->n_namesz + 3) & ~3);
			len = nh->n_descsz;
			if (nh->n_type == NT_MINIX_ELFCORE_GREGS) {
				*size = len;
				if (len != sizeof(gregset_t) || off + len > end)
					return -1;
				memcpy(gregs, buf + off, len);
				return 0;
			}
			off += (len + 3) & ~3;
		}
	}
	return -1;
}

static void check_core_dump(void)
{
	char path[32];
	gregset_t gregs;	/* struct stackframe_s */
	size_t size = 0;
	int status = 0;
	pid_t pid;

	pid = fork();
	if (pid == 0) {
		/* An invalid instruction causes SIGILL, which dumps core. */
		__asm__ __volatile__("movq %0, %%r13\n\tud2"
		    : : "i" (CORE_R13) : "r13");
		_exit(1);
	}
	check("fork a child that dumps core", pid > 0);
	if (pid <= 0)
		return;
	check("the child dumps core",
	    waitpid(pid, &status, 0) == pid && WIFSIGNALED(status) &&
	    WTERMSIG(status) == SIGILL && WCOREDUMP(status));

	/* Only the low 8 bits have the signal and the core flag. */
	check("the wait status is exactly the signal and the core flag",
	    status == (SIGILL | WCOREFLAG));
	snprintf(path, sizeof(path), "/core.%d", (int)pid);
	memset(&gregs, 0, sizeof(gregs));
	check("the core file has a register note of the size of gregset_t",
	    read_core_gregs(path, &gregs, &size) == 0);
	printf("core: note size %zu, rip 0x%lx, r13 0x%lx\n", size,
	    (long)gregs.pc, (long)gregs.r13);
	check("the register note has the registers at the fault",
	    (uint64_t)gregs.r13 == CORE_R13 &&
	    gregs.pc > 0x400000 && gregs.pc < 0x1000000);
	unlink(path);
}

static void check_exit_status(void)
{
	int status = 0;
	pid_t pid;

	pid = fork();
	if (pid == 0)
		_exit(200);
	check("the wait status of exit(200) is exactly 200 << 8",
	    pid > 0 && waitpid(pid, &status, 0) == pid &&
	    status == (200 << 8));
}

static ucontext_t swap_main, swap_func;
static char swap_stack[16384] __attribute__((aligned(16)));

static void swap_target(void)
{
	swapcontext(&swap_func, &swap_main);
}

/* Run each function in a child: a misaligned call gives SIGSEGV. */
static void check_jmp_alignment(void)
{
	static jmp_buf jb;
	static sigjmp_buf sjb;
	volatile int stage = 0;
	sigset_t set, mask;
	int status = 0;
	pid_t pid;

	pid = fork();
	if (pid == 0) {
		if (setjmp(jb) == 0)
			longjmp(jb, 1);
		stage = 1;
		sigemptyset(&set);
		sigaddset(&set, SIGUSR1);
		if (sigsetjmp(sjb, 1) == 0) {
			sigprocmask(SIG_BLOCK, &set, NULL);
			siglongjmp(sjb, 1);
		}
		/* siglongjmp restores the mask that sigsetjmp saved. */
		sigprocmask(SIG_BLOCK, NULL, &mask);
		if (sigismember(&mask, SIGUSR1))
			_exit(2);
		stage = 2;
		if (getcontext(&swap_func) != 0)
			_exit(3);
		swap_func.uc_stack.ss_sp = swap_stack;
		swap_func.uc_stack.ss_size = sizeof(swap_stack);
		swap_func.uc_link = NULL;
		makecontext(&swap_func, swap_target, 0);
		if (swapcontext(&swap_main, &swap_func) != 0)
			_exit(4);
		_exit(stage == 2 ? 0 : 5);
	}
	check("setjmp, sigsetjmp and swapcontext call C with an aligned stack",
	    pid > 0 && waitpid(pid, &status, 0) == pid && status == 0);
	if (status != 0)
		printf("jmp child status 0x%x\n", status);
}

#define EXHAUST_CHUNK	(1024 * 1024)
#define EXHAUST_LIMIT	(64 * 1024)	/* chunks: more than any test memory */

static void check_memory_exhaustion(void)
{
	int status = 0, n;
	pid_t pid;

	pid = fork();
	if (pid == 0) {
		for (n = 0; n < EXHAUST_LIMIT; n++) {
			if (mmap(NULL, EXHAUST_CHUNK, PROT_READ | PROT_WRITE,
			    MAP_ANON | MAP_PRIVATE | MAP_PREALLOC | MAP_CONTIG,
			    -1, 0) == MAP_FAILED)
				_exit(0);
		}
		_exit(1);
	}
	check("VM refuses a contiguous mapping when no free range is left",
	    pid > 0 && waitpid(pid, &status, 0) == pid && status == 0);
	/* VM must still work after the refusals. */
	pid = fork();
	if (pid == 0)
		_exit(3);
	check("fork works after memory exhaustion",
	    pid > 0 && waitpid(pid, &status, 0) == pid && status == (3 << 8));
}

static void check_fork_exec(void)
{
	char *args[] = { "sh", "-c", "exit 7", NULL };
	char *env[] = { NULL };
	pid_t pid;
	int status = 0;

	pid = fork();
	if (pid == 0) {
		execve("/bin/sh", args, env);
		_exit(127);
	}
	check("fork", pid > 0);
	if (pid <= 0)
		return;
	check("wait for the child", waitpid(pid, &status, 0) == pid);
	printf("child status 0x%x\n", status);
	check("the child shell exits with 7",
	    WIFEXITED(status) && WEXITSTATUS(status) == 7);
}

int main(int argc, char **argv)
{
	int fd;

	/* Process 1 starts without open files. */
	if ((fd = open("/dev/console", O_RDWR)) < 0)
		return 1;
	if (fd != STDIN_FILENO)
		dup2(fd, STDIN_FILENO);
	dup2(STDIN_FILENO, STDOUT_FILENO);
	dup2(STDIN_FILENO, STDERR_FILENO);

	printf("initcheck: start\n");
	check_kerninfo();
	check_exec_stack(argc, argv);
	check("page faults above 4 GB grow the stack", grow_stack());
	check_console_write();
	check_fork_exec();
	check_signal_call();
	check_signal_interrupt();
	check_mcontext();
	check_ptrace();
	check_core_dump();
	check_exit_status();
	check_jmp_alignment();
	check_memory_exhaustion();
	bench_getpid();
	printf("initcheck: done, %d failures\n", failures);
	fflush(stdout);

	sync();
	reboot(RB_POWERDOWN, NULL);
	return 1;
}
