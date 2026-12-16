/* Random numbers for the framework: see minix_kern.h. */
#include <minix_kern.h>
static inline uint32_t
cprng_fast32(void)
{
	uint32_t v;

	dtrace_minix_random(&v, sizeof(v));
	return v;
}

static inline uint64_t
cprng_fast64(void)
{
	uint64_t v;

	dtrace_minix_random(&v, sizeof(v));
	return v;
}
