/*
 * The NetBSD kernel header <sys/select.h>: see nbkpi.h. Code without _KERNEL
 * gets the header of the system.
 */
#ifndef _KERNEL
#include_next <sys/select.h>
#else
#include <nbkpi.h>
#endif
