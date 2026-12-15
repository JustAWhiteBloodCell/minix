/*	minix/u64.h					Author: Kees J. Bot
 *								7 Dec 1995
 * Functions to manipulate 64 bit disk addresses.
 */
#ifndef _MINIX__U64_H
#define _MINIX__U64_H

#include <sys/types.h>

/*
 * Each half is 32 bits on all architectures. The type is unsigned long, so
 * that "%lx" prints it; on LP64 the value must be masked to 32 bits.
 */
static inline unsigned long ex64lo(u64_t i)
{
	return (unsigned long)(u32_t)i;
}

static inline unsigned long ex64hi(u64_t i)
{
	return (unsigned long)(u32_t)(i >> 32);
}

static inline u64_t make64(unsigned long lo, unsigned long hi)
{
	return ((u64_t)(u32_t)hi << 32) | (u32_t)lo;
}

#endif /* _MINIX__U64_H */
