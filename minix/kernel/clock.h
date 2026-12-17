#ifndef __CLOCK_H__
#define __CLOCK_H__

#include "kernel/kernel.h"
#include "arch_clock.h"

int boot_cpu_init_timer(unsigned freq);
int app_cpu_init_timer(unsigned freq);

int timer_int_handler(void);

int init_local_timer(unsigned freq);
/* stop the local timer ticking */
void stop_local_timer(void);
/* let the time tick again with the original settings after it was stopped */
void restart_local_timer(void);
int register_local_timer_handler(irq_handler_t handler);

/* the ticks of the boot CPU since the last call, from the TSC */
unsigned arch_ticks_elapsed(void);
/* 1 if the local timer can expire after more than a tick */
int arch_idle_timer_ok(void);
/* set the local timer to expire after 'ticks' ticks */
void arch_idle_timer_set(unsigned ticks);
/* stop the local timer, with no EOI; restart_local_timer() starts a tick */
void arch_timer_cancel(void);

/* start the time page of the processes, if the TSC allows it */
void arch_timepage_init(void);

void clock_timepage_update(void);
unsigned clock_idle_start(void);
void clock_idle_end(void);
int clock_tickless(void);

u64_t ms_2_cpu_time(unsigned ms);
unsigned cpu_time_2_ms(u64_t cpu_time);

#endif /* __CLOCK_H__ */
