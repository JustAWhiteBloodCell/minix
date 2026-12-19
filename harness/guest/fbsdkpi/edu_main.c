/*
 * A system service that runs the FreeBSD driver edu.c with the PCI bus of
 * the FreeBSD driver shim (libfbsdkpi). edu.sh starts it with RS on a node
 * that has the edu device of QEMU.
 *
 * The service also checks that a thread uses the resources of its
 * process. Root cause of the failure: the kernel kept the I/O ports, the
 * memory ranges and the IRQ lines in the privilege structure of each
 * slot, and a thread got a copy of the privilege structure of its process
 * when it started. The PCI server gives the resources of a device to the
 * process when the driver reserves the device (pci_reserve), thus a thread
 * that started before the reservation did not get them: VM refused to map
 * the BAR for it, and the kernel refused its IRQ policy. A driver host
 * starts threads (taskqueues, callouts) before it attaches its drivers.
 *
 * The service writes the messages of the driver and a "FAIL:" line for
 * each failure to the file that its first argument gives, then "done".
 * Then it waits until RS stops it.
 */
#include <minix/drivers.h>
#include <minix/vm.h>
#include <sys/mman.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <fbsdkpi/fbsdkpi.h>

extern int edu_failures, edu_attached, edu_interrupts;
extern unsigned long edu_bar_phys, edu_bar_size;
extern int edu_irq;
void edu_detach_all(void);

static pthread_mutex_t early_mtx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t early_cv = PTHREAD_COND_INITIALIZER;
static int early_go, early_done;

static int
sef_cb_init(int type, sef_init_info_t *info)
{

	return OK;
}

/*
 * A thread that starts before the driver reserves the device. When the
 * driver is attached, it maps the BAR and sets a policy for the IRQ line.
 */
static void *
early_thread(void *arg)
{
	volatile uint32_t *bar;
	int r, hook;

	pthread_mutex_lock(&early_mtx);
	while (!early_go)
		pthread_cond_wait(&early_cv, &early_mtx);
	pthread_mutex_unlock(&early_mtx);

	bar = vm_map_phys(SELF, (void *)edu_bar_phys, edu_bar_size);
	if (bar == MAP_FAILED) {
		fprintf(stderr, "FAIL: a thread that started before "
		    "pci_reserve cannot map the BAR\n");
		edu_failures++;
	} else {
		if ((bar[0] & 0xff) != 0xed) {
			fprintf(stderr, "FAIL: the thread reads 0x%x from the "
			    "BAR\n", bar[0]);
			edu_failures++;
		}
		vm_unmap_phys(SELF, (void *)bar, edu_bar_size);
	}
	hook = 0;
	if ((r = sys_irqsetpolicy(edu_irq, 0, &hook)) != OK) {
		fprintf(stderr, "FAIL: a thread that started before "
		    "pci_reserve cannot set a policy for IRQ %d (%d)\n",
		    edu_irq, r);
		edu_failures++;
	} else
		sys_irqrmpolicy(&hook);

	pthread_mutex_lock(&early_mtx);
	early_done = 1;
	pthread_cond_signal(&early_cv);
	pthread_mutex_unlock(&early_mtx);
	return NULL;
}

int
main(int argc, char **argv)
{
	pthread_t tid;
	message m;
	int fd, r, status;

	sef_setcb_init_fresh(sef_cb_init);
	sef_startup();
	if (argc < 2 || (fd = open(argv[1], O_WRONLY | O_TRUNC)) < 0)
		return 1;
	/* The messages of the shim go to stderr. */
	dup2(fd, STDERR_FILENO);
	setvbuf(stderr, NULL, _IONBF, 0);

	if ((r = pthread_create(&tid, NULL, early_thread, NULL)) != 0) {
		fprintf(stderr, "FAIL: pthread_create gives %d\n", r);
		edu_failures++;
	}

	fbsdkpi_init();
	if ((r = fbsdkpi_pci_init()) != 0) {
		fprintf(stderr, "FAIL: fbsdkpi_pci_init gives %d\n", r);
		edu_failures++;
	}
	if (!edu_attached) {
		fprintf(stderr, "FAIL: the edu driver is not attached\n");
		edu_failures++;
	} else {
		pthread_mutex_lock(&early_mtx);
		early_go = 1;
		pthread_cond_signal(&early_cv);
		while (!early_done)
			pthread_cond_wait(&early_cv, &early_mtx);
		pthread_mutex_unlock(&early_mtx);
		pthread_join(tid, NULL);
	}
	edu_detach_all();

	fprintf(stderr, "%d interrupts, %d failures\ndone\n", edu_interrupts,
	    edu_failures);

	for (;;)
		sef_receive_status(ANY, &m, &status);
}
