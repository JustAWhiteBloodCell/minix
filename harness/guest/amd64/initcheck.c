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
 *    reads its arguments through ps_strings).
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
#include <minix/type.h>
#include <minix/param.h>
#include <fcntl.h>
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
	bench_getpid();
	printf("initcheck: done, %d failures\n", failures);
	fflush(stdout);

	sync();
	reboot(RB_POWERDOWN, NULL);
	return 1;
}
