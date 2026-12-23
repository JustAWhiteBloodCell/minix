/*
 * explicit_bzero: write zeroes to memory that the program does not read
 * again, for example a key. The compiler cannot remove the call, because
 * explicit_memset() writes through a volatile function pointer. OpenBSD,
 * FreeBSD and glibc have the same function.
 */

#include "namespace.h"
#include <string.h>

#ifdef __weak_alias
__weak_alias(explicit_bzero,_explicit_bzero)
#endif

void
explicit_bzero(void *b, size_t len)
{

	(void)explicit_memset(b, 0, len);
}
