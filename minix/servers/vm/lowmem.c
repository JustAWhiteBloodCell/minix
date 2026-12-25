/* Low memory: the notification of the services with caches, and the page
 * faults that wait for free memory.
 *
 * A service with a cache (for example the ARC of the zfs service) asks for
 * the notification with VM_LOWMEM. When the pages that a user process can get
 * (alloc_user_pages()) go below LOW_PAGES, VM sends an asynchronous
 * notification to each of these services: VM never waits for a service. VM
 * sends it again after the free pages went above HIGH_PAGES, and each
 * RETRY_TICKS while page faults wait: the ARC makes its target smaller by the
 * missing free memory at each notification (arc_lowmem()).
 *
 * A page fault of a user process that gets ENOMEM waits in the wait list: the
 * process stays in its page fault, as when it waits for a page of a file. VM
 * tries the page fault again when the free pages go above RETRY_PAGES (each
 * pass of the main loop examines this, thus after each free of memory), and
 * each RETRY_TICKS (an alarm of the clock). The retries start after the entry
 * that got memory last, thus all waiting processes get memory in turn. After
 * WAIT_SECONDS without success, the page fault fails as when there is no wait
 * (SIGSEGV).
 *
 * All functions run in exclusive mode (the caller has the VM lock).
 */
#define _SYSTEM 1

#include <minix/callnr.h>
#include <minix/com.h>
#include <minix/config.h>
#include <minix/const.h>
#include <minix/endpoint.h>
#include <minix/ipc.h>
#include <minix/sysutil.h>
#include <minix/syslib.h>
#include <minix/bitmap.h>

#include <errno.h>
#include <string.h>

#include "glo.h"
#include "proto.h"
#include "util.h"

#define NR_LOWMEM_SERVICES	16
#define LOW_PAGES	(alloc_reserve_pages())
#define HIGH_PAGES	(2 * alloc_reserve_pages())
#define RETRY_PAGES	16
#define WAIT_SECONDS	5
#define RETRY_TICKS	(sys_hz() / 10 > 0 ? sys_hz() / 10 : 1)

static endpoint_t services[NR_LOWMEM_SERVICES];
static int nr_services;
static int notified;		/* TRUE after a notification for low memory */
static clock_t last_notify;	/* the tick of the last notification */

static struct lowmem_wait {
	endpoint_t ep;		/* NONE: a free entry */
	vir_bytes addr;
	u32_t err;
	clock_t deadline;	/* the page fault fails after this tick */
	int busy;		/* lowmem_retry() handles the entry */
} waits[NR_PROCS];
static int nr_waits;
static int next_wait;		/* the first entry of the next retry */
static int alarm_set;

/*===========================================================================*
 *				lowmem_notify				     *
 *===========================================================================*/
static void lowmem_notify(void)
{
	int i, r;
	clock_t now = getticks();

	notified = TRUE;
	if (now - last_notify < RETRY_TICKS)
		return;		/* at most one each RETRY_TICKS */
	last_notify = now;
	for (i = 0; i < nr_services; i++)
		if ((r = ipc_notify(services[i])) != OK)
			printf("VM: low-memory notification to %d: %d\n",
				services[i], r);
}

/*===========================================================================*
 *				lowmem_alarm				     *
 *===========================================================================*/
static void lowmem_alarm(void)
{
	int r;

	if (alarm_set || nr_waits == 0)
		return;
	if ((r = sys_setalarm(RETRY_TICKS, FALSE)) != OK)
		panic("VM: sys_setalarm failed: %d", r);
	alarm_set = TRUE;
}

/*===========================================================================*
 *				do_lowmem				     *
 *===========================================================================*/
int do_lowmem(message *m)
{
/* The caller asks for the low-memory notification. */
	int i;

	for (i = 0; i < nr_services; i++)
		if (services[i] == m->m_source)
			return OK;
	if (nr_services == NR_LOWMEM_SERVICES)
		return ENOSPC;
	services[nr_services++] = m->m_source;
	return OK;
}

/*===========================================================================*
 *				lowmem_wait				     *
 *===========================================================================*/
int lowmem_wait(endpoint_t ep, vir_bytes addr, u32_t err)
{
/* The page fault of user process 'ep' got ENOMEM. Keep it in the wait list
 * and return TRUE, or return FALSE if it waited WAIT_SECONDS already: the
 * page fault then fails.
 */
	struct lowmem_wait *w, *free_w = NULL;

	for (w = waits; w < &waits[NR_PROCS]; w++) {
		if (w->ep == ep) {
			w->busy = FALSE;
			if ((long)(getticks() - w->deadline) > 0) {
				w->ep = NONE;
				nr_waits--;
				printf("VM: no memory for the page fault of %d "
					"after %d s\n", ep, WAIT_SECONDS);
				return FALSE;
			}
			return TRUE;
		}
		if (w->ep == NONE && free_w == NULL)
			free_w = w;
	}
	if (free_w == NULL)
		return FALSE;
	free_w->ep = ep;
	free_w->addr = addr;
	free_w->err = err;
	free_w->deadline = getticks() + WAIT_SECONDS * sys_hz();
	free_w->busy = FALSE;
	nr_waits++;
	lowmem_notify();
	lowmem_alarm();
	return TRUE;
}

/*===========================================================================*
 *				lowmem_retry				     *
 *===========================================================================*/
static void lowmem_retry(void)
{
/* Try the waiting page faults again. A page fault that gets ENOMEM again
 * stays in the list (lowmem_wait() clears 'busy').
 */
	struct lowmem_wait *w;
	int i, start = next_wait;

	for (i = 0; i < NR_PROCS && nr_waits > 0; i++) {
		w = &waits[(start + i) % NR_PROCS];
		if (w->ep == NONE)
			continue;
		if (vm_is_ending(w->ep)) {
			w->ep = NONE;
			nr_waits--;
			continue;
		}
		w->busy = TRUE;
		pagefault_retry(w->ep, w->addr, w->err);
		if (w->busy) {
			w->ep = NONE;
			nr_waits--;
			next_wait = (w - waits + 1) % NR_PROCS;
		}
	}
}

/*===========================================================================*
 *				lowmem_check				     *
 *===========================================================================*/
void lowmem_check(void)
{
/* The main loop calls this for each message. */
	int pages = alloc_user_pages();

	if (!notified && pages < LOW_PAGES && nr_services > 0)
		lowmem_notify();
	else if (notified && pages > HIGH_PAGES)
		notified = FALSE;
	if (nr_waits > 0 && pages > RETRY_PAGES)
		lowmem_retry();
}

/*===========================================================================*
 *				lowmem_clock				     *
 *===========================================================================*/
void lowmem_clock(void)
{
/* The alarm of the clock: each RETRY_TICKS while page faults wait. */
	alarm_set = FALSE;
	if (nr_waits == 0)
		return;
	lowmem_notify();
	lowmem_retry();
	lowmem_alarm();
}

/*===========================================================================*
 *				lowmem_exit				     *
 *===========================================================================*/
void lowmem_exit(endpoint_t ep)
{
/* Process 'ep' ends: remove it from the lists. */
	struct lowmem_wait *w;
	int i;

	for (i = 0; i < nr_services; i++)
		if (services[i] == ep) {
			services[i] = services[--nr_services];
			break;
		}
	for (w = waits; w < &waits[NR_PROCS] && nr_waits > 0; w++)
		if (w->ep == ep) {
			w->ep = NONE;
			nr_waits--;
		}
}

/*===========================================================================*
 *				lowmem_init				     *
 *===========================================================================*/
void lowmem_init(void)
{
	struct lowmem_wait *w;

	for (w = waits; w < &waits[NR_PROCS]; w++)
		w->ep = NONE;
	nr_waits = 0;
	nr_services = 0;
}
