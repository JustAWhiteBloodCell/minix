/*
 * c11_float: the C11 macros of <float.h>: FLT_DECIMAL_DIG, DBL_DECIMAL_DIG,
 * LDBL_DECIMAL_DIG, the TRUE_MIN values and the HAS_SUBNORM values.
 *
 * Root cause: <sys/float_ieee754.h> had only the C99 macros, thus the
 * Intel compiler of Mesa (brw_print.cpp, C++17) did not compile. The check
 * compiles in C11 mode with _POSIX_C_SOURCE, which hides the extensions,
 * and examines the values for amd64.
 */
#include <float.h>
#include <stdio.h>

static int failures;

static void
check(int ok, const char *what)
{
	if (!ok) {
		printf("FAIL: %s\n", what);
		failures++;
	}
}

int
main(void)
{
	check(FLT_DECIMAL_DIG == 9, "FLT_DECIMAL_DIG is 9");
	check(DBL_DECIMAL_DIG == 17, "DBL_DECIMAL_DIG is 17");
	check(LDBL_DECIMAL_DIG == 21, "LDBL_DECIMAL_DIG is 21 (x87 long double)");
	check(FLT_TRUE_MIN > 0 && FLT_TRUE_MIN < FLT_MIN &&
	    FLT_TRUE_MIN / 2 == 0, "FLT_TRUE_MIN is the smallest float");
	check(DBL_TRUE_MIN > 0 && DBL_TRUE_MIN < DBL_MIN &&
	    DBL_TRUE_MIN / 2 == 0, "DBL_TRUE_MIN is the smallest double");
	check(LDBL_TRUE_MIN > 0 && LDBL_TRUE_MIN < LDBL_MIN,
	    "LDBL_TRUE_MIN is less than LDBL_MIN");
	check(FLT_HAS_SUBNORM == 1 && DBL_HAS_SUBNORM == 1 &&
	    LDBL_HAS_SUBNORM == 1, "the HAS_SUBNORM values are 1");
	if (failures == 0)
		printf("c11_float: all checks pass\n");
	return failures != 0;
}
