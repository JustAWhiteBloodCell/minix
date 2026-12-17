/*
 * The NetBSD kernel header <sys/file.h>: see nbkpi.h. Code without _KERNEL
 * gets the header of the system.
 */
#ifndef _KERNEL
#include_next <sys/file.h>
#else
#include <nbkpi.h>
#endif
