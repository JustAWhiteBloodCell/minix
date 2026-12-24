/*
 * If CPUID shows FSGSBASE (leaf 7, EBX bit 0), a process can use
 * RDFSBASE, WRFSBASE, RDGSBASE and WRGSBASE, and the bases that it sets
 * stay after context switches, after kernel calls and in a child of fork.
 *
 * Root cause: the kernel did not set CR4.FSGSBASE, and the instructions
 * gave SIGILL. The run-time linker of FreeBSD sets its TLS base with
 * WRFSBASE when CPUID shows FSGSBASE: on a real computer (the T480) each
 * dynamic FreeBSD program stopped with SIGILL. The QEMU CPU of the nodes
 * does not have FSGSBASE: start the node with "-cpu host" to run the check.
 */
#include <sys/wait.h>

#include <sched.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <unistd.h>

static int failures;

static void
check(int ok, const char *what)
{
	if (!ok) {
		printf("FAIL: %s\n", what);
		failures++;
	}
}

static void
on_sigill(int sig)
{
	(void)sig;
	printf("FAIL: RDFSBASE gives SIGILL, but CPUID shows FSGSBASE\n");
	_exit(1);
}

static int
has_fsgsbase(void)
{
	uint32_t a, b, c, d;

	__asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d)
	    : "a"(0), "c"(0));
	if (a < 7)
		return 0;
	__asm__ volatile("cpuid" : "=a"(a), "=b"(b), "=c"(c), "=d"(d)
	    : "a"(7), "c"(0));
	return b & 1;
}

static uint64_t
rdfs(void)
{
	uint64_t v;

	__asm__ volatile("rdfsbase %0" : "=r"(v));
	return v;
}

static uint64_t
rdgs(void)
{
	uint64_t v;

	__asm__ volatile("rdgsbase %0" : "=r"(v));
	return v;
}

static void
wrgs(uint64_t v)
{
	__asm__ volatile("wrgsbase %0" : : "r"(v));
}

static void
wrfs(uint64_t v)
{
	__asm__ volatile("wrfsbase %0" : : "r"(v));
}

int
main(void)
{
	uint64_t fs, gs = 0x123456789000ULL;
	int i, status;
	pid_t pid;

	setvbuf(stdout, NULL, _IONBF, 0);
	alarm(30);
	if (!has_fsgsbase()) {
		printf("fsgsbase: SKIP (the CPU does not have FSGSBASE)\n");
		return 0;
	}
	signal(SIGILL, on_sigill);

	fs = rdfs();
	wrgs(gs);
	for (i = 0; i < 100; i++) {
		sched_yield();
		(void)getpid();
	}
	usleep(20000);
	check(rdgs() == gs, "the base of %gs stays after context switches");
	check(rdfs() == fs, "the base of %fs stays after context switches");

	/* Change the TLS base and put it back with no call between. */
	wrfs(fs + 0x1000);
	i = (rdfs() == fs + 0x1000);
	wrfs(fs);
	check(i, "WRFSBASE then RDFSBASE");

	if ((pid = fork()) == 0)
		_exit(rdgs() == gs ? 0 : 1);
	check(pid > 0 && waitpid(pid, &status, 0) == pid &&
	    WIFEXITED(status) && WEXITSTATUS(status) == 0,
	    "a child of fork has the base of %gs of its parent");
	wrgs(0);

	printf("fsgsbase: %s\n", failures ? "FAIL" : "PASS");
	return failures ? 1 : 0;
}
