#ifndef _I386_CONST_H
#define _I386_CONST_H

/*
 * The clock ticks 1000 times each second, as HZ of FreeBSD. A timer ends at
 * a tick, so a short sleep or time-out takes one to two ticks. The boot
 * option hz changes the value. An idle CPU does not take the ticks.
 */
#define DEFAULT_HZ        1000

#endif /* #ifndef _I386_CONST_H */
