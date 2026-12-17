/*
 * The NetBSD kernel header <sys/vnode.h>: see nbkpi.h. Code without _KERNEL
 * gets the header of the system.
 */
#ifndef _KERNEL
#include_next <sys/vnode.h>
#else
#include <nbkpi.h>
#endif
