/*
 * The NetBSD kernel header <sys/systm.h>: see nbkpi.h. Code without _KERNEL
 * gets the header of the system.
 */
#ifndef _KERNEL
#include_next <sys/systm.h>
#else
#include <nbkpi.h>
#endif
