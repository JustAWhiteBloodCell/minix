/*
 * A shared object with an IFUNC symbol for lazybind.c. When the program
 * first calls lazy_target() through its PLT, the dynamic linker binds the
 * symbol: _rtld_bind_start calls _rtld_bind, which calls the resolver.
 * The resolver records its frame address, so that the program can check
 * the stack alignment that the dynamic linker gives to C code.
 */
#include <stdint.h>

uintptr_t lazy_resolver_frame;
int lazy_resolver_calls;

static int
lazy_impl(void)
{
	return 42;
}

void *lazy_resolver(void);

void *
lazy_resolver(void)
{
	lazy_resolver_frame = (uintptr_t)__builtin_frame_address(0);
	lazy_resolver_calls++;
	return (void *)lazy_impl;
}

__asm__(".globl lazy_target\n"
	".type lazy_target, @gnu_indirect_function\n"
	".set lazy_target, lazy_resolver\n");
