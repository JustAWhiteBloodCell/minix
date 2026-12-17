/*
 * The NetBSD kernel header <sys/sysctl.h>: see nbkpi.h. Code without _KERNEL
 * gets the header of the system.
 */
#ifndef _KERNEL
#include_next <sys/sysctl.h>
#else
#include <nbkpi.h>
#endif
