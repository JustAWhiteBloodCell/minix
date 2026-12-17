/*
 * The NetBSD kernel header <sys/filedesc.h>: see nbkpi.h. Code without _KERNEL
 * gets the header of the system.
 */
#ifndef _KERNEL
#include_next <sys/filedesc.h>
#else
#include <nbkpi.h>
#endif
