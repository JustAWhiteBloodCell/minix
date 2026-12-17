/*
 * The NetBSD kernel header <sys/kauth.h>: see nbkpi.h. Code without _KERNEL
 * gets the header of the system.
 */
#ifndef _KERNEL
#include_next <sys/kauth.h>
#else
#include <nbkpi.h>
#endif
