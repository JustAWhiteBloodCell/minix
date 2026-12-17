/*
 * Kernel event trace: see ktrace.h. Each CPU writes only its own ring, with
 * interrupts disabled, thus the rings need no lock.
 */
#include "kernel/kernel.h"
#include <stdlib.h>

#include "arch_proto.h"

unsigned ktr_mask;
struct ktr_entry ktr_ring[CONFIG_MAX_CPUS][KTR_ENTRIES];
unsigned ktr_next[CONFIG_MAX_CPUS];	/* the count of events of each CPU */

/* Read the classes of events from the boot parameter "ktrace". */
void ktr_init(void)
{
	char *value;

	value = env_get("ktrace");
	ktr_mask = value ? strtoul(value, NULL, 0) : 0;
}

void ktr_log(unsigned type, int a, int b, int c, int d)
{
	const unsigned cpu = cpuid;
	struct ktr_entry *e;

	e = &ktr_ring[cpu][ktr_next[cpu]++ & (KTR_ENTRIES - 1)];
	read_tsc_64(&e->tsc);
	e->type = type;
	e->a = a;
	e->b = b;
	e->c = c;
	e->d = d;
}
