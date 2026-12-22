/*
 * libfbsdvfs: calculate_crc32c() of FreeBSD. FreeBSD selects the function
 * for the CPU with an indirect function (ifunc) of the kernel linker. Here
 * the program calls the function that selects it.
 */
#include <sys/param.h>
#include <sys/systm.h>
#include <machine/ifunc.h>

#undef DEFINE_IFUNC
#define DEFINE_IFUNC(qual, ret_type, name, args)			\
	static ret_type (*name##_resolver(void)) args;			\
	ret_type							\
	name args							\
	{								\
		static ret_type (*func) args;				\
									\
		if (func == NULL)					\
			func = name##_resolver();			\
		return (func(crc32c, buffer, length));			\
	}								\
	static ret_type (*name##_resolver(void)) args

#include <libkern/gsb_crc32.c>
