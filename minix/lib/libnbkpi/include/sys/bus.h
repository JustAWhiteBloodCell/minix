/*
 * The NetBSD kernel header <sys/bus.h>: see nbkpi.h. Code without _KERNEL
 * gets the header of the system.
 */
#ifndef _KERNEL
#include_next <sys/bus.h>
#else
#include <nbkpi.h>
#endif
