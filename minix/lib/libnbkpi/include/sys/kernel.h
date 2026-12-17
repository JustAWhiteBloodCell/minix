/*
 * The NetBSD kernel header <sys/kernel.h>: see nbkpi.h. Code without _KERNEL
 * gets the header of the system.
 */
#ifndef _KERNEL
#include_next <sys/kernel.h>
#else
#include <nbkpi.h>
#endif
