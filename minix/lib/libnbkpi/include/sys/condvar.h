/*
 * The NetBSD kernel header <sys/condvar.h>: see nbkpi.h. Code without _KERNEL
 * gets the header of the system.
 */
#ifndef _KERNEL
#include_next <sys/condvar.h>
#else
#include <nbkpi.h>
#endif
