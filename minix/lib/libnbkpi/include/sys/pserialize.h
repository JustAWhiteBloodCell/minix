/*
 * The NetBSD kernel header <sys/pserialize.h>: see nbkpi.h. Code without _KERNEL
 * gets the header of the system.
 */
#ifndef _KERNEL
#include_next <sys/pserialize.h>
#else
#include <nbkpi.h>
#endif
