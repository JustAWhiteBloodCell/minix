/*
 * The NetBSD kernel header <sys/lock.h>: see nbkpi.h. Code without _KERNEL
 * gets the header of the system.
 */
#ifndef _KERNEL
#include_next <sys/lock.h>
#else
#include <nbkpi.h>
#endif
