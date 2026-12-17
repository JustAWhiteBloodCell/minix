/*
 * The NetBSD kernel header <sys/signalvar.h>: see nbkpi.h. Code without _KERNEL
 * gets the header of the system.
 */
#ifndef _KERNEL
#include_next <sys/signalvar.h>
#else
#include <nbkpi.h>
#endif
