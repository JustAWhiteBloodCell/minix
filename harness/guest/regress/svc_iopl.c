/*
 * A test service for the I/O privilege level (IOPL) of the threads of a
 * system service. A driver of the FreeBSD driver shim (for example i915)
 * calls sys_enable_iop(SELF) one time, and then uses the port
 * instructions (inb(), outb()) in any of its threads.
 *
 * Root cause of the failure: the kernel set the IOPL only in the registers
 * of the thread that called sys_enable_iop(). sys_exec() of a new thread
 * reset its flags register (arch_proc_reset()), and a thread that existed
 * before the call did not get the IOPL. A port instruction in such a
 * thread caused a general protection fault, and the service stopped with
 * SIGSEGV. On a ThinkPad T480, i915 stopped when the display power well
 * came on again (intel_vga_reset_io_mem() in a thread of the driver).
 *
 * The service checks the IOPL bits of the flags register (not only that
 * the port instruction works):
 *   - in the thread that calls sys_enable_iop(),
 *   - in a thread that exists before the call,
 *   - in a thread that the service makes after the call.
 * A thread that had no IOPL before the call reads a port: the kernel must
 * then give it the IOPL of its process, not a signal. The service reads
 * port 0x80 (the POST code port), which has no side effect.
 *
 * The service writes "ok" or the failures to the file that its first
 * argument gives. Then it waits until RS stops it.
 */
#include <minix/drivers.h>
#include <minix/sysutil.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define IOPL_BITS	0x3000UL
#define POST_PORT	0x80

static char result[1024];
static volatile int iop_given, early_done;

static void fail(const char *what, unsigned long value)
{
	size_t n = strlen(result);

	snprintf(result + n, sizeof(result) - n, "FAIL: %s (0x%lx)\n", what,
	    value);
}

static unsigned long read_flags(void)
{
	unsigned long flags;

	__asm__ volatile("pushf; pop %0" : "=r" (flags));
	return flags;
}

static void read_port(void)
{
	unsigned char v;

	__asm__ volatile("inb %w1, %0" : "=a" (v) : "Nd" (POST_PORT));
	(void)v;
}

/* A thread that exists before the call to sys_enable_iop(). */
static void *early_main(void *arg)
{
	unsigned long flags;

	(void)arg;
	while (!iop_given)
		sched_yield();
	flags = read_flags();
	if ((flags & IOPL_BITS) == IOPL_BITS)
		fail("a thread that existed before sys_enable_iop() has the "
		    "IOPL before its first port instruction", flags);
	read_port();
	flags = read_flags();
	if ((flags & IOPL_BITS) != IOPL_BITS)
		fail("a thread that existed before sys_enable_iop() has no "
		    "IOPL after a port instruction", flags);
	early_done = 1;
	return NULL;
}

/* A thread that the service makes after the call to sys_enable_iop(). */
static void *late_main(void *arg)
{
	unsigned long flags;

	(void)arg;
	flags = read_flags();
	if ((flags & IOPL_BITS) != IOPL_BITS)
		fail("a new thread has no IOPL", flags);
	else
		read_port();
	return NULL;
}

static int sef_cb_init(int type, sef_init_info_t *info)
{
	return OK;
}

int main(int argc, char **argv)
{
	pthread_t early, late;
	unsigned long flags;
	message m;
	int out_fd, r, status;

	sef_setcb_init_fresh(sef_cb_init);
	sef_startup();

	if (argc < 2 || (out_fd = open(argv[1], O_WRONLY | O_TRUNC)) < 0)
		return 1;

	if ((r = pthread_create(&early, NULL, early_main, NULL)) != 0)
		fail("pthread_create of the early thread failed", r);

	if ((r = sys_enable_iop(SELF)) != OK)
		fail("sys_enable_iop failed", r);
	flags = read_flags();
	if ((flags & IOPL_BITS) != IOPL_BITS)
		fail("the thread that called sys_enable_iop() has no IOPL",
		    flags);
	else
		read_port();
	iop_given = 1;

	if ((r = pthread_create(&late, NULL, late_main, NULL)) != 0)
		fail("pthread_create of the new thread failed", r);
	else
		pthread_join(late, NULL);
	pthread_join(early, NULL);
	if (!early_done)
		fail("the early thread did not end its check", 0);

	if (result[0] == '\0')
		strcpy(result, "ok\n");
	write(out_fd, result, strlen(result));
	close(out_fd);

	for (;;)
		sef_receive_status(ANY, &m, &status);
}
