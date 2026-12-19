/*
 * Check the FreeBSD driver shim (libfbsdkpi): kobj, newbus, kthread(9),
 * mutex(9), sleep(9), taskqueue(9) and callout(9) in a process.
 *
 * The program is FreeBSD kernel code: a bus driver "testbus" on the root
 * bus and a device driver "testdev" on testbus. The identify method of
 * testbus adds the bus; its attach method adds three devices. A device
 * reads an instance variable from its bus through BUS_READ_IVAR(), thus
 * the kobj dispatch goes from the child to the parent driver.
 *
 * Compile it with the flags of FreeBSD code (see the regress entry in
 * harness/mxh/suites.py) and link it with -lfbsdkpi -lpthread.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <sys/bus.h>
#include <sys/callout.h>
#include <sys/kernel.h>
#include <sys/kthread.h>
#include <sys/lock.h>
#include <sys/module.h>
#include <sys/mutex.h>
#include <sys/proc.h>
#include <sys/taskqueue.h>

#include <fbsdkpi.h>

#include "bus_if.h"
#include "device_if.h"

#define NDEVS		3
#define IVAR_BASE	7	/* the bus gives unit * 10 + IVAR_BASE */

static int failures;

#define CHECK(cond, ...) do {						\
	if (!(cond)) {							\
		printf("FAIL: " __VA_ARGS__);				\
		printf("\n");						\
		failures++;						\
	}								\
} while (0)

/* The order of the attach and detach calls of the devices. */
static int attach_order[NDEVS], nattach;
static int detach_order[NDEVS], ndetach;
static int testbus_attached;

struct testdev_softc {
	device_t	dev;
	int		ivar;
	char		pad[100];
};

static int
testdev_probe(device_t dev)
{

	device_set_desc(dev, "test device");
	return (BUS_PROBE_DEFAULT);
}

static int
testdev_attach(device_t dev)
{
	struct testdev_softc *sc = device_get_softc(dev);
	uintptr_t v;
	int error;

	CHECK(sc->dev == NULL && sc->pad[99] == 0,
	    "the softc of %s is not new and zeroed", device_get_nameunit(dev));
	sc->dev = dev;
	error = BUS_READ_IVAR(device_get_parent(dev), dev, 0, &v);
	CHECK(error == 0, "BUS_READ_IVAR gives error %d", error);
	sc->ivar = (int)v;
	if (nattach < NDEVS)
		attach_order[nattach++] = device_get_unit(dev);
	return (0);
}

static int
testdev_detach(device_t dev)
{

	if (ndetach < NDEVS)
		detach_order[ndetach++] = device_get_unit(dev);
	return (0);
}

static device_method_t testdev_methods[] = {
	DEVMETHOD(device_probe,		testdev_probe),
	DEVMETHOD(device_attach,	testdev_attach),
	DEVMETHOD(device_detach,	testdev_detach),
	DEVMETHOD_END
};

DEFINE_CLASS_0(testdev, testdev_driver, testdev_methods,
    sizeof(struct testdev_softc));
DRIVER_MODULE(testdev, testbus, testdev_driver, NULL, NULL);

static void
testbus_identify(driver_t *driver, device_t parent)
{

	if (device_find_child(parent, "testbus", DEVICE_UNIT_ANY) == NULL)
		device_add_child(parent, "testbus", DEVICE_UNIT_ANY);
}

static int
testbus_probe(device_t dev)
{

	device_set_desc(dev, "test bus");
	return (BUS_PROBE_DEFAULT);
}

static int
testbus_attach(device_t dev)
{
	int i;

	for (i = 0; i < NDEVS; i++)
		device_add_child(dev, "testdev", DEVICE_UNIT_ANY);
	bus_attach_children(dev);
	testbus_attached = 1;
	return (0);
}

static int
testbus_read_ivar(device_t dev, device_t child, int index, uintptr_t *result)
{

	if (index != 0)
		return (ENOENT);
	*result = device_get_unit(child) * 10 + IVAR_BASE;
	return (0);
}

static device_method_t testbus_methods[] = {
	DEVMETHOD(device_identify,	testbus_identify),
	DEVMETHOD(device_probe,		testbus_probe),
	DEVMETHOD(device_attach,	testbus_attach),
	DEVMETHOD(device_detach,	bus_generic_detach),
	DEVMETHOD(bus_read_ivar,	testbus_read_ivar),
	DEVMETHOD_END
};

DEFINE_CLASS_0(testbus, testbus_driver, testbus_methods, 0);
DRIVER_MODULE(testbus, root, testbus_driver, NULL, NULL);

static void
check_newbus(void)
{
	devclass_t dc;
	device_t bus, dev;
	struct testdev_softc *sc;
	int i, error;

	root_bus_configure();
	CHECK(testbus_attached, "testbus did not attach");
	dc = devclass_find("testdev");
	CHECK(dc != NULL, "no devclass testdev");
	if (dc == NULL)
		return;
	CHECK(devclass_get_count(dc) == NDEVS, "%d testdev devices, not %d",
	    devclass_get_count(dc), NDEVS);
	CHECK(nattach == NDEVS, "%d attach calls, not %d", nattach, NDEVS);
	for (i = 0; i < NDEVS; i++) {
		dev = devclass_get_device(dc, i);
		CHECK(dev != NULL, "no testdev%d", i);
		if (dev == NULL)
			continue;
		CHECK(device_is_attached(dev), "testdev%d is not attached", i);
		CHECK(strcmp(device_get_desc(dev), "test device") == 0,
		    "testdev%d has the description \"%s\"", i,
		    device_get_desc(dev));
		sc = device_get_softc(dev);
		CHECK(sc->dev == dev, "the softc of testdev%d is not the one "
		    "that attach got", i);
		CHECK(sc->ivar == i * 10 + IVAR_BASE, "testdev%d got the "
		    "instance variable %d, not %d", i, sc->ivar,
		    i * 10 + IVAR_BASE);
		CHECK(attach_order[i] == i, "attach call %d was for unit %d",
		    i, attach_order[i]);
		/* testdev has no shutdown method: the default gives 0. */
		CHECK(DEVICE_SHUTDOWN(dev) == 0, "the default method of "
		    "DEVICE_SHUTDOWN does not give 0");
	}

	bus = devclass_get_device(devclass_find("testbus"), 0);
	CHECK(bus != NULL, "no testbus0");
	if (bus == NULL)
		return;
	error = device_detach(bus);
	CHECK(error == 0, "device_detach(testbus0) gives %d", error);
	CHECK(ndetach == NDEVS, "%d detach calls, not %d", ndetach, NDEVS);
	error = device_delete_children(bus);
	CHECK(error == 0, "device_delete_children gives %d", error);
	CHECK(devclass_get_count(dc) == 0, "%d testdev devices after the "
	    "delete", devclass_get_count(dc));
}

/* The threads of the mutex check. */
#define MTX_THREADS	4
#define MTX_LOOPS	200000

static struct mtx test_mtx;
static int counter, threads_done;

static void
mtx_thread(void *arg)
{
	int i;

	for (i = 0; i < MTX_LOOPS; i++) {
		mtx_lock(&test_mtx);
		counter++;
		mtx_unlock(&test_mtx);
	}
	mtx_lock(&test_mtx);
	threads_done++;
	wakeup(&threads_done);
	mtx_unlock(&test_mtx);
	kthread_exit();
}

static void
check_mutex(void)
{
	int error, i;

	for (i = 0; i < MTX_THREADS; i++) {
		error = kthread_add(mtx_thread, NULL, NULL, NULL, 0, 0,
		    "mtx%d", i);
		CHECK(error == 0, "kthread_add gives %d", error);
	}
	mtx_lock(&test_mtx);
	while (threads_done < MTX_THREADS) {
		error = msleep(&threads_done, &test_mtx, 0, "mtxwait", 20 * hz);
		if (error == EWOULDBLOCK)
			break;
	}
	CHECK(threads_done == MTX_THREADS, "%d of %d threads ended",
	    threads_done, MTX_THREADS);
	CHECK(counter == MTX_THREADS * MTX_LOOPS, "the counter is %d, not %d",
	    counter, MTX_THREADS * MTX_LOOPS);
	mtx_unlock(&test_mtx);
}

static int task_ran;
static struct thread *task_td;

static void
task_func(void *arg, int pending)
{

	mtx_lock(&test_mtx);
	task_ran++;
	task_td = curthread;
	wakeup(&task_ran);
	mtx_unlock(&test_mtx);
}

static void
check_taskqueue(void)
{
	struct task task;

	TASK_INIT(&task, 0, task_func, NULL);
	taskqueue_enqueue(taskqueue_bus, &task);
	mtx_lock(&test_mtx);
	while (task_ran == 0)
		if (msleep(&task_ran, &test_mtx, 0, "task", 10 * hz) ==
		    EWOULDBLOCK)
			break;
	mtx_unlock(&test_mtx);
	CHECK(task_ran == 1, "the task ran %d times, not once", task_ran);
	CHECK(task_td != NULL && task_td != curthread,
	    "the task did not run in the thread of the taskqueue");
	taskqueue_drain(taskqueue_bus, &task);
}

static struct callout test_callout;
static int callout_ran;
static sbintime_t callout_time;

static void
callout_func(void *arg)
{

	mtx_assert(&test_mtx, MA_OWNED);
	callout_ran++;
	callout_time = sbinuptime();
	wakeup(&callout_ran);
}

static void
check_callout(void)
{
	sbintime_t start, elapsed;
	int r;

	callout_init_mtx(&test_callout, &test_mtx, 0);

	/* A callout that runs: the function holds the mutex. */
	mtx_lock(&test_mtx);
	start = sbinuptime();
	callout_reset_sbt(&test_callout, 20 * SBT_1MS, 0, callout_func, NULL,
	    0);
	CHECK(callout_pending(&test_callout), "the callout is not pending");
	while (callout_ran == 0)
		if (msleep(&callout_ran, &test_mtx, 0, "callout", 10 * hz) ==
		    EWOULDBLOCK)
			break;
	CHECK(callout_ran == 1, "the callout ran %d times, not once",
	    callout_ran);
	elapsed = callout_time - start;
	CHECK(elapsed >= 20 * SBT_1MS && elapsed < 2 * SBT_1S,
	    "the callout ran after %d ms, not after 20 ms",
	    (int)(elapsed / SBT_1MS));
	/* The callout thread can still hold the callout for a short time
	 * after the function: then callout_stop() cancels it and gives 1.
	 * callout_drain() waits until the callout thread is done with it.
	 */
	mtx_unlock(&test_mtx);
	callout_drain(&test_callout);
	mtx_lock(&test_mtx);
	r = callout_stop(&test_callout);
	CHECK(r == -1, "callout_stop of a callout that is not pending "
	    "gives %d, not -1", r);

	/* A callout that the holder of the mutex stops before it runs. */
	callout_reset_sbt(&test_callout, 50 * SBT_1MS, 0, callout_func, NULL,
	    0);
	r = callout_stop(&test_callout);
	CHECK(r == 1, "callout_stop of a pending callout gives %d, not 1", r);
	CHECK(!callout_pending(&test_callout),
	    "the callout is pending after callout_stop");
	mtx_unlock(&test_mtx);
	pause("wait", hz / 10);
	CHECK(callout_ran == 1, "a stopped callout ran");
	callout_drain(&test_callout);
}

int main(void);

int
main(void)
{

	fbsdkpi_init();
	mtx_init(&test_mtx, "test", NULL, MTX_DEF);

	check_newbus();
	check_mutex();
	check_taskqueue();
	check_callout();

	printf("%s: %d failures\n", failures ? "FAIL" : "ok", failures);
	return (failures != 0);
}
