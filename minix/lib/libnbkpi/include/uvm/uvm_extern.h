/*
 * The NetBSD kernel header <uvm/uvm_extern.h>: see nbkpi.h. Code without _KERNEL
 * gets the header of the system.
 */
#ifndef _KERNEL
#include_next <uvm/uvm_extern.h>
#else
#include <nbkpi.h>
#endif
