/*
 * The NetBSD kernel header <sys/kmem.h>: see nbkpi.h. Code without _KERNEL
 * gets the header of the system.
 */
#ifndef _KERNEL
#include_next <sys/kmem.h>
#else
#include <nbkpi.h>
#endif
