/*
 * The NetBSD kernel header <sys/intr.h>: see nbkpi.h. Code without _KERNEL
 * gets the header of the system.
 */
#ifndef _KERNEL
#include_next <sys/intr.h>
#else
#include <nbkpi.h>
#endif
