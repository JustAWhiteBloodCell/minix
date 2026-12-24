/*
 * hello: the first FreeBSD program with the C library of FreeBSD
 * (docs/freebsd-compat.md, step 1). The harness builds it static and
 * dynamic. It checks that the start code of the FreeBSD libc runs (TLS,
 * malloc, stdio) and that the program sees FreeBSD: getosreldate(3) and
 * uname(3) through sysctl.
 *
 * It writes a FAIL: line for each failure and exits with status 1 if a
 * check fails.
 */
#include <sys/param.h>
#include <sys/utsname.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static __thread int tls_value = 42;

int
main(int argc, char **argv)
{
	struct utsname u;
	char *p;
	int fail = 0;

	(void) argc;
	if (tls_value != 42) {
		printf("FAIL: TLS value %d, not 42\n", tls_value);
		fail = 1;
	}
	if ((p = malloc(100000)) == NULL) {
		printf("FAIL: malloc\n");
		fail = 1;
	} else {
		memset(p, 'x', 100000);
		free(p);
	}
	if (getosreldate() < 1500000) {
		printf("FAIL: getosreldate %d\n", getosreldate());
		fail = 1;
	}
	if (uname(&u) != 0 || strcmp(u.sysname, "FreeBSD") != 0) {
		printf("FAIL: uname sysname '%s'\n", u.sysname);
		fail = 1;
	}
	if (getpid() <= 0) {
		printf("FAIL: getpid\n");
		fail = 1;
	}
	printf("%s: %s\n", argv[0], fail ? "FAIL" : "PASS");
	return fail;
}
