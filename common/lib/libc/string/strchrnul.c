/*
 * strchrnul(3): find the first occurrence of a character in a string.
 * If the character is not in the string, return a pointer to the
 * terminating NUL (not NULL). glibc, FreeBSD and NetBSD 8 have this
 * function, and ported software (for example OpenRC) uses it.
 */

#include <sys/cdefs.h>

#if !defined(_KERNEL) && !defined(_STANDALONE)
#include <assert.h>
#include <string.h>
#else
#include <lib/libkern/libkern.h>
#endif

char *
strchrnul(const char *p, int ch)
{
	const char cmp = ch;

	_DIAGASSERT(p != NULL);

	for (; *p != cmp && *p != '\0'; ++p)
		continue;
	return __UNCONST(p);
}
