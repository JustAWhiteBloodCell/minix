/*
 * The NetBSD kernel header <sys/proc.h>: see nbkpi.h. Code without _KERNEL
 * gets the header of the system.
 */
#ifndef _KERNEL
#include_next <sys/proc.h>
#else
#include <nbkpi.h>
#endif
