/*
 * The NetBSD kernel header <sys/module.h>: see nbkpi.h. Code without _KERNEL
 * gets the header of the system.
 */
#ifndef _KERNEL
#include_next <sys/module.h>
#else
#include <nbkpi.h>
#endif
