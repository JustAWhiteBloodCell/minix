/*
 * sincos: sincos() and sincosf() of libm (FreeBSD and glibc have them).
 *
 * Root cause: libm had no sincos(), thus mesa-demos (es2gears) did not
 * compile. The check compares the results with sin() and cos().
 */
#include <math.h>
#include <stdio.h>

int
main(void)
{
	double s, c;
	float sf, cf;
	int failures = 0;

	sincos(1.25, &s, &c);
	sincosf(1.25f, &sf, &cf);
	if (s != sin(1.25) || c != cos(1.25)) {
		printf("FAIL: sincos() differs from sin() and cos()\n");
		failures++;
	}
	if (sf != sinf(1.25f) || cf != cosf(1.25f)) {
		printf("FAIL: sincosf() differs from sinf() and cosf()\n");
		failures++;
	}
	if (failures == 0)
		printf("sincos: all checks pass\n");
	return failures != 0;
}
