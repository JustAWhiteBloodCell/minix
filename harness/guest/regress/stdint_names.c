/*
 * The fixed-width integer types of <stdint.h>, <sys/types.h>, <unistd.h>
 * and <netinet/in.h> are typedef names, not macros.
 *
 * Root cause: the headers defined each type also as a macro, for example
 * "#define uint64_t __uint64_t", to mark it as defined. The preprocessor
 * then changed the type name in token pasting and in stringification:
 * OpenSSL 3 makes functions such as safe_muldiv_uint64_t with
 * "safe_muldiv_ ## type", and got safe_muldiv___uint64_t. The headers use
 * the _BSD_<TYPE>_T_ guards of NetBSD, which do not change the names.
 */
#include <sys/types.h>
#include <netinet/in.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define STR(x)		#x
#define XSTR(x)		STR(x)
#define PASTE(a, b)	a ## b
#define XPASTE(a, b)	PASTE(a, b)

/* Makes the function "twice_<type>". */
#define TWICE(type) \
	static type XPASTE(twice_, type)(type v) { return (type)(v * 2); }

TWICE(int8_t)
TWICE(uint8_t)
TWICE(int16_t)
TWICE(uint16_t)
TWICE(int32_t)
TWICE(uint32_t)
TWICE(int64_t)
TWICE(uint64_t)
TWICE(intptr_t)
TWICE(uintptr_t)

static int failures;

static void
check(const char *expanded, const char *name)
{
	if (strcmp(expanded, name) != 0) {
		printf("FAIL: %s is a macro for %s\n", name, expanded);
		failures++;
	}
}

int
main(void)
{
	check(XSTR(int8_t), "int8_t");
	check(XSTR(uint8_t), "uint8_t");
	check(XSTR(int16_t), "int16_t");
	check(XSTR(uint16_t), "uint16_t");
	check(XSTR(int32_t), "int32_t");
	check(XSTR(uint32_t), "uint32_t");
	check(XSTR(int64_t), "int64_t");
	check(XSTR(uint64_t), "uint64_t");
	check(XSTR(intptr_t), "intptr_t");
	check(XSTR(uintptr_t), "uintptr_t");

	if (twice_int8_t(3) != 6 || twice_uint8_t(3) != 6 ||
	    twice_int16_t(3) != 6 || twice_uint16_t(3) != 6 ||
	    twice_int32_t(3) != 6 || twice_uint32_t(3) != 6 ||
	    twice_int64_t(3) != 6 || twice_uint64_t(3) != 6 ||
	    twice_intptr_t(3) != 6 || twice_uintptr_t(3) != 6) {
		printf("FAIL: a pasted function gives a wrong value\n");
		failures++;
	}
	return failures != 0;
}
