/*
 * A service that shares the IRQ line of a disk driver and waits in its
 * initialization. The check irq_init_rs in harness/mxh/suites.py uses it.
 *
 * Arguments: the IRQ line, and the seconds to wait in the initialization.
 *
 * The kernel masks a shared IRQ line after an interrupt until each driver
 * on the line enables its IRQ hook again. A driver that waits for RS cannot
 * do that. At the end of its initialization, a service told RS the result
 * with a call that waited for the reply of RS. If RS waited for VFS at that
 * time, for example to read the executable of a different service, and VFS
 * waited for the disk on the same IRQ line, the line stayed masked: no
 * process continued. The root cause: the service waited for RS after a
 * fresh start.
 */
#include <minix/drivers.h>
#include <stdio.h>
#include <stdlib.h>

static int irq, hook_id, delay;

static int sef_cb_init(int type, sef_init_info_t *info)
{
	int r;

	hook_id = 0;
	if ((r = sys_irqsetpolicy(irq, 0, &hook_id)) != OK)
		return r;
	/* An interrupt on the line now masks it until the IRQ hook of this
	 * service is enabled again.
	 */
	tickdelay(sys_hz() * delay);
	return OK;
}

static void sef_cb_signal(int signo)
{
	if (signo != SIGTERM)
		return;
	sys_irqrmpolicy(&hook_id);
	exit(0);
}

int main(int argc, char **argv)
{
	message m;
	int status;

	env_setargs(argc, argv);
	if (argc != 3)
		return 1;
	irq = atoi(argv[1]);
	delay = atoi(argv[2]);
	sef_setcb_init_fresh(sef_cb_init);
	sef_setcb_signal_handler(sef_cb_signal);
	sef_startup();
	for (;;) {
		if (sef_receive_status(ANY, &m, &status) != OK)
			continue;
		if (is_ipc_notify(status) && m.m_source == HARDWARE)
			sys_irqenable(&hook_id);
	}
}
