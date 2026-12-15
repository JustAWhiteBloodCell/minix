/*
 * Check that the dynamic linker calls C code with the stack alignment of
 * the ABI when it binds a PLT entry on the first call (lazy binding).
 *
 * The PLT pushes two words and jumps to _rtld_bind_start, which saves the
 * registers and calls _rtld_bind. On x86_64 a C function must start with
 * %rsp 8 bytes below a multiple of 16; then its frame pointer is a multiple
 * of 16. If _rtld_bind starts with another alignment, aligned SSE stores in
 * the dynamic linker fault (for example in _lwp_self when another thread
 * holds the lock of the dynamic linker). The resolver of an IFUNC symbol
 * runs in the frame of _rtld_bind, so it sees the same alignment.
 */
#include <stdint.h>
#include <stdio.h>

extern uintptr_t lazy_resolver_frame;
extern int lazy_resolver_calls;
int lazy_target(void);

static int failures;

static void
check(const char *what, int ok)
{
	printf("%s  %s\n", ok ? "PASS" : "FAIL", what);
	if (!ok)
		failures++;
}

int
main(void)
{
	int calls_before = lazy_resolver_calls;
	int value;

	value = lazy_target();
	check("the first call binds the symbol and calls the resolver",
	    lazy_resolver_calls == calls_before + 1);
	check("the bound function gives its value", value == 42);
#ifdef __x86_64__
	printf("      frame of the resolver: %#lx\n",
	    (unsigned long)lazy_resolver_frame);
	check("the resolver has the stack alignment of the ABI",
	    lazy_resolver_frame % 16 == 0);
#endif
	return failures ? 1 : 0;
}
