/*
 * The NetBSD kernel header <sys/malloc.h>: see nbkpi.h. Code without _KERNEL
 * gets the header of the system.
 */
#ifndef _KERNEL
#include_next <sys/malloc.h>
#else
#include <nbkpi.h>
#endif
