/*
 * console_secure: root can log in on the console. The name that ttyname(3)
 * gives for the console has an entry in /etc/ttys that is secure.
 *
 * login(1) takes the name of its terminal from ttyname(3), and refuses
 * root ("Login incorrect or refused on this terminal.") if getttynam(3)
 * finds no secure entry for that name. Root cause of the failure: devfs
 * gives the first virtual terminal (tty minor 0) two names, "console" and
 * "ttyv0", and ttyname(3) gives "ttyv0". /etc/ttys had only "console", so
 * root could not log in on the console of a computer.
 *
 * The check opens each name of tty minor 0 that /dev has (console, ttyv0),
 * gets its name with ttyname(3), and looks for a secure entry with
 * getttynam(3).
 */
#include <sys/stat.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <ttyent.h>
#include <unistd.h>

static int
check(const char *path)
{
	struct ttyent *t;
	const char *name, *base;
	int fd;

	if ((fd = open(path, O_RDONLY | O_NOCTTY | O_NONBLOCK)) < 0) {
		printf("%s: not present\n", path);
		return 0;
	}
	name = ttyname(fd);
	close(fd);
	if (name == NULL) {
		printf("FAIL: ttyname(3) gives no name for %s\n", path);
		return 1;
	}
	base = strncmp(name, "/dev/", 5) == 0 ? name + 5 : name;
	if ((t = getttynam(base)) == NULL) {
		printf("FAIL: %s has the name %s, which has no entry in "
		    "/etc/ttys: login(1) refuses root on it\n", path, base);
		return 1;
	}
	if (!(t->ty_status & TTY_SECURE)) {
		printf("FAIL: the entry %s of /etc/ttys is not secure\n", base);
		return 1;
	}
	printf("%s: name %s, secure\n", path, base);
	return 0;
}

int
main(void)
{
	int failures = 0;

	failures += check("/dev/console");
	failures += check("/dev/ttyv0");
	return failures != 0;
}
