/*
 * Check SA_SIGINFO (POSIX.1-2024 sigaction()): a handler of SA_SIGINFO gets
 * a siginfo_t with the signal, the cause (si_code), the sender of kill()
 * (si_pid, si_uid) and the address of a fault (si_addr).
 *
 * Root cause: <signal.h> did not define SA_SIGINFO on MINIX, and PM and the
 * kernel did not give a siginfo_t to a handler. The kernel signal frame had
 * no siginfo_t, PM did not record the sender of a signal, and the page
 * fault signals of VM (sys_kill) and the CPU exceptions of the kernel did
 * not tell the fault address. Programs such as the X server use si_addr of
 * SIGBUS to find the memory of a client that became invalid.
 */

#include <sys/mman.h>
#include <sys/types.h>

#include <errno.h>
#include <fcntl.h>
#include <setjmp.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#ifndef SA_SIGINFO
#error "SA_SIGINFO is not defined"
#endif

static volatile sig_atomic_t got;
static siginfo_t info;
static void *uctx;
static sigjmp_buf env;
static int failures;

static void
fail(const char *what)
{
	printf("FAIL: %s\n", what);
	failures++;
}

static void
handler(int signo, siginfo_t *si, void *uc)
{
	got = signo;
	if (si != NULL)
		info = *si;
	uctx = uc;
}

static void
fault_handler(int signo, siginfo_t *si, void *uc)
{
	handler(signo, si, uc);
	siglongjmp(env, 1);
}

static volatile sig_atomic_t plain_got;

static void
plain_handler(int signo)
{
	plain_got = signo;
}

static void
catch(int signo, void (*fn)(int, siginfo_t *, void *))
{
	struct sigaction sa;

	memset(&sa, 0, sizeof(sa));
	sa.sa_sigaction = fn;
	sa.sa_flags = SA_SIGINFO;
	sigemptyset(&sa.sa_mask);
	if (sigaction(signo, &sa, NULL) != 0) {
		perror("sigaction");
		exit(2);
	}
	got = 0;
	memset(&info, 0, sizeof(info));
	uctx = NULL;
}

static void
check_kill(void)
{
	catch(SIGUSR1, handler);
	if (kill(getpid(), SIGUSR1) != 0) {
		perror("kill");
		exit(2);
	}
	if (got != SIGUSR1) {
		fail("kill(): the SA_SIGINFO handler did not run");
		return;
	}
	if (info.si_signo != SIGUSR1)
		fail("kill(): si_signo is not SIGUSR1");
	if (info.si_code != SI_USER)
		fail("kill(): si_code is not SI_USER");
	if (info.si_pid != getpid())
		fail("kill(): si_pid is not the sender");
	if (info.si_uid != getuid())
		fail("kill(): si_uid is not the real user ID of the sender");
	if (uctx == NULL)
		fail("kill(): the third argument of the handler is NULL");
}

static void
check_segv(void)
{
	long pagesize = sysconf(_SC_PAGESIZE);
	volatile char *p;

	/* An address in a page that is not mapped. */
	p = mmap(NULL, pagesize, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE,
	    -1, 0);
	if (p == MAP_FAILED || munmap((void *)p, pagesize) != 0) {
		perror("mmap");
		exit(2);
	}
	p += 24;
	catch(SIGSEGV, fault_handler);
	if (sigsetjmp(env, 1) == 0) {
		*p = 1;
		fail("SIGSEGV: a write to a page that is not mapped did not fault");
		return;
	}
	if (got != SIGSEGV || info.si_signo != SIGSEGV)
		fail("SIGSEGV (not mapped): si_signo is not SIGSEGV");
	if (info.si_code != SEGV_MAPERR)
		fail("SIGSEGV (not mapped): si_code is not SEGV_MAPERR");
	if (info.si_addr != (void *)p) {
		printf("si_addr %p, address %p\n", info.si_addr, (void *)p);
		fail("SIGSEGV (not mapped): si_addr is not the fault address");
	}

	/* An address in a page that the process may not write. */
	p = mmap(NULL, pagesize, PROT_READ, MAP_ANON | MAP_PRIVATE, -1, 0);
	if (p == MAP_FAILED) {
		perror("mmap");
		exit(2);
	}
	p += 40;
	catch(SIGSEGV, fault_handler);
	if (sigsetjmp(env, 1) == 0) {
		*p = 1;
		fail("SIGSEGV: a write to a read-only page did not fault");
		return;
	}
	if (info.si_code != SEGV_ACCERR)
		fail("SIGSEGV (read-only): si_code is not SEGV_ACCERR");
	if (info.si_addr != (void *)p)
		fail("SIGSEGV (read-only): si_addr is not the fault address");
}

static void
check_bus(void)
{
	long pagesize = sysconf(_SC_PAGESIZE);
	char path[] = "/tmp/siginfo.XXXXXX";
	volatile char *p;
	int fd;

	/* A page of a file mapping after the end of the file. */
	if ((fd = mkstemp(path)) < 0 || ftruncate(fd, pagesize) != 0) {
		perror("mkstemp");
		exit(2);
	}
	p = mmap(NULL, 2 * pagesize, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	if (p == MAP_FAILED) {
		perror("mmap");
		exit(2);
	}
	unlink(path);
	close(fd);
	p += pagesize + 8;
	catch(SIGBUS, fault_handler);
	if (sigsetjmp(env, 1) == 0) {
		(void)*p;
		fail("SIGBUS: a read after the end of a mapped file did not "
		    "fault");
		return;
	}
	if (got != SIGBUS || info.si_signo != SIGBUS)
		fail("SIGBUS: si_signo is not SIGBUS");
	if (info.si_code != BUS_OBJERR && info.si_code != BUS_ADRERR)
		fail("SIGBUS: si_code is not BUS_OBJERR or BUS_ADRERR");
	if (info.si_addr != (void *)p)
		fail("SIGBUS: si_addr is not the fault address");
}

static volatile int zero;

static void
check_fpe(void)
{
	volatile int r;

	catch(SIGFPE, fault_handler);
	if (sigsetjmp(env, 1) == 0) {
		r = 1 / zero;
		(void)r;
		fail("SIGFPE: a division by zero did not fault");
		return;
	}
	if (got != SIGFPE || info.si_signo != SIGFPE)
		fail("SIGFPE: si_signo is not SIGFPE");
	if (info.si_code != FPE_INTDIV)
		fail("SIGFPE: si_code is not FPE_INTDIV");
	if ((uintptr_t)info.si_addr < (uintptr_t)check_fpe ||
	    (uintptr_t)info.si_addr >= (uintptr_t)check_fpe + 4096)
		fail("SIGFPE: si_addr is not in the function that faults");
}

static void
check_plain(void)
{
	struct sigaction sa;

	/* A handler without SA_SIGINFO works as before. */
	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = plain_handler;
	sigemptyset(&sa.sa_mask);
	if (sigaction(SIGUSR2, &sa, NULL) != 0) {
		perror("sigaction");
		exit(2);
	}
	kill(getpid(), SIGUSR2);
	if (plain_got != SIGUSR2)
		fail("a handler without SA_SIGINFO did not run");
}

int
main(void)
{
	alarm(30);
	check_kill();
	check_segv();
	check_bus();
	check_fpe();
	check_plain();
	if (failures == 0)
		printf("siginfo: all checks pass\n");
	return failures == 0 ? 0 : 1;
}
