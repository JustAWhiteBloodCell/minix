/*
 * The NetBSD kernel header <sys/atomic.h>: see nbkpi.h. Code without _KERNEL
 * gets the header of the system.
 */
#ifndef _KERNEL
#include_next <sys/atomic.h>
#else
#include <nbkpi.h>
#endif
