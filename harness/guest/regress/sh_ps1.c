/*
 * Check that sh(1) drops privileges when the real and effective user IDs
 * are different, with and without PS1 in the environment.
 *
 * When sh drops privileges, it sets a new PS1. It must not free a PS1 text
 * that it did not allocate, for example a PS1 from the environment.
 *
 * Install the program set-user-ID root and run it as a different user.
 * It exits with status 0 only if all checks pass.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int failures;

static void check(const char *title, int ok)
{
	printf("%s  %s\n", ok ? "PASS" : "FAIL", title);
	failures += !ok;
}

/* Run 'id -u' with sh. Return the user ID that it prints, or -1. */
static long sh_euid(void)
{
	FILE *fp;
	long uid = -1;

	if ((fp = popen("id -u", "r")) == NULL)
		return -1;
	if (fscanf(fp, "%ld", &uid) != 1)
		uid = -1;
	if (pclose(fp) != 0)
		uid = -1;
	return uid;
}

int main(void)
{
	setvbuf(stdout, NULL, _IONBF, 0);

	if (geteuid() != 0 || getuid() == 0) {
		printf("FAIL  run as a user that is not root, set-user-ID "
		    "root\n");
		return 1;
	}

	unsetenv("PS1");
	check("sh drops privileges, no PS1 in environment",
	    sh_euid() == (long)getuid());

	setenv("PS1", "x", 1);
	check("sh drops privileges, PS1 in environment",
	    sh_euid() == (long)getuid());

	return failures != 0;
}
