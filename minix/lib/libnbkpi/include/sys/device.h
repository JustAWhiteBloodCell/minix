/*
 * The NetBSD kernel header <sys/device.h>: see nbkpi.h. Code without _KERNEL
 * gets the header of the system.
 */
#ifndef _KERNEL
#include_next <sys/device.h>
#else
#include <nbkpi.h>
#endif
