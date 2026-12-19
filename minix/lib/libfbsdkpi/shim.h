/*
 * The functions that the files of the FreeBSD part of the shim use from
 * each other. They are not FreeBSD functions.
 */
#ifndef _FBSDKPI_SHIM_H_
#define _FBSDKPI_SHIM_H_

struct thread;

/* proc.c: a new struct thread joins proc0; its POSIX thread ends. */
void	fbsdkpi_thread_link(struct thread *td);
void	fbsdkpi_thread_unlink(struct thread *td);

/* clock.c: start the clock thread (fbsdkpi_init()). */
void	fbsdkpi_clock_start(void);

#endif /* !_FBSDKPI_SHIM_H_ */
