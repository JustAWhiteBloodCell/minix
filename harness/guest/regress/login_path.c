/*
 * Check that a login session finds the programs of the system administrator.
 *
 * sshd(8) sets PATH with setusercontext(3) and LOGIN_SETPATH, which reads the
 * capability "path" of the login class in /etc/login.conf. The program does
 * the same for root, and then looks for programs of /sbin and /usr/sbin.
 *
 * Root cause of an issue: "ssh root@HOST newfs" gave "not found". The system
 * had no /etc/login.conf, and setusercontext() then uses _PATH_DEFPATH, which
 * has no sbin directory.
 *
 * Usage: login_path
 */
#include <sys/types.h>
#include <err.h>
#include <login_cap.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int
in_path(const char *path, const char *prog)
{
	char *copy, *dir, *next, file[1024];
	int found = 0;

	if ((next = copy = strdup(path)) == NULL)
		err(1, "strdup");
	while (!found && (dir = strsep(&next, ":")) != NULL) {
		snprintf(file, sizeof(file), "%s/%s", dir, prog);
		found = access(file, X_OK) == 0;
	}
	free(copy);
	return found;
}

int
main(void)
{
	static const char *const progs[] = { "newfs", "fsck_ffs", "sshd", "ls" };
	struct passwd *pw;
	const char *path;
	size_t i;
	int failures = 0;

	if ((pw = getpwnam("root")) == NULL)
		errx(1, "no user root");
	unsetenv("PATH");
	if (setusercontext(NULL, pw, pw->pw_uid, LOGIN_SETPATH) != 0)
		err(1, "setusercontext");
	if ((path = getenv("PATH")) == NULL)
		errx(1, "setusercontext did not set PATH");
	for (i = 0; i < sizeof(progs) / sizeof(progs[0]); i++) {
		if (!in_path(path, progs[i])) {
			printf("FAIL: %s is not in the PATH of a session of "
			    "root: %s\n", progs[i], path);
			failures++;
		}
	}
	if (failures == 0)
		printf("ok: PATH is %s\n", path);
	return failures != 0;
}
