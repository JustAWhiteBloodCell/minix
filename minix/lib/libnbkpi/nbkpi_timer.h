/* The libsys timer of libnbkpi (timer.c), for thread.c. */
#ifndef _NBKPI_TIMER_H_
#define _NBKPI_TIMER_H_

/* Call nbkpi_timers_expire() at the clock tick time, or later. */
void	nbkpi_alarm(clock_t);
void	nbkpi_alarm_cancel(void);
/* Run the expired timers; the main loop calls this for CLOCK. */
void	nbkpi_clock(clock_t);
/* Return true if the clock tick a is not after b. */
int	nbkpi_time_before_eq(clock_t, clock_t);

/* thread.c */
void	nbkpi_timers_expire(void);

#endif /* !_NBKPI_TIMER_H_ */
