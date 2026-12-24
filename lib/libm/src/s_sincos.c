/*
 * sincos(x, s, c) and sincosf(x, s, c) give the sine and the cosine of x
 * in one call, as in FreeBSD and glibc.
 */

#include <sys/cdefs.h>
#include "namespace.h"

#include "math.h"
#include "math_private.h"

void
sincos(double x, double *s, double *c)
{
	*s = sin(x);
	*c = cos(x);
}

void
sincosf(float x, float *s, float *c)
{
	*s = sinf(x);
	*c = cosf(x);
}
