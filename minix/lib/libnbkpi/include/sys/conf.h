/*
 * The NetBSD kernel header <sys/conf.h>: see nbkpi.h. Code without _KERNEL
 * gets the header of the system.
 */
#ifndef _KERNEL
#include_next <sys/conf.h>
#else
#include <nbkpi.h>
#endif
