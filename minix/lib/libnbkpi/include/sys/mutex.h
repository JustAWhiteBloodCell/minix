/*
 * The NetBSD kernel header <sys/mutex.h>: see nbkpi.h. Code without _KERNEL
 * gets the header of the system.
 */
#ifndef _KERNEL
#include_next <sys/mutex.h>
#else
#include <nbkpi.h>
#endif
