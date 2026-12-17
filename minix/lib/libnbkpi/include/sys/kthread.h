/*
 * The NetBSD kernel header <sys/kthread.h>: see nbkpi.h. Code without _KERNEL
 * gets the header of the system.
 */
#ifndef _KERNEL
#include_next <sys/kthread.h>
#else
#include <nbkpi.h>
#endif
