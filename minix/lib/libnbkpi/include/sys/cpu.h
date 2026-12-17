/*
 * The NetBSD kernel header <sys/cpu.h>: see nbkpi.h. Code without _KERNEL
 * gets the header of the system.
 */
#ifndef _KERNEL
#include_next <sys/cpu.h>
#else
#include <nbkpi.h>
#endif
