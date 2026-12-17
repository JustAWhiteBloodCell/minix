/*
 * The NetBSD kernel header <sys/syslog.h>: see nbkpi.h. Code without _KERNEL
 * gets the header of the system.
 */
#ifndef _KERNEL
#include_next <sys/syslog.h>
#else
#include <nbkpi.h>
#endif
