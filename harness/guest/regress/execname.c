/*
 * The aux vector of a new program has AT_SUN_EXECNAME: the path of the
 * program file, as the exec call gave it. sshd uses it (getexecpath) and
 * does not start if the path is not absolute.
 *
 * Root cause of the check: VFS set the name only for dynamically linked
 * programs, thus a static program got an empty name. And VFS copied the
 * name after a lookup had changed the path buffer: a lookup leaves the
 * part of the path in the last file system, thus /usr/sbin/sshd became
 * /sbin/sshd.
 *
 * Run the check with an absolute path on a different file system than
 * the root file system (for example /usr). The name must be argv[0].
 */
#include <sys/exec_elf.h>

#include <stdint.h>
#include <stdio.h>
#include <string.h>

const void *_dlauxinfo(void);

int
main(int argc, char **argv)
{
	const AuxInfo *aux;

	(void)argc;
	for (aux = _dlauxinfo(); aux->a_type != AT_NULL; aux++) {
		if (aux->a_type != AT_SUN_EXECNAME)
			continue;
		if (strcmp((const char *)(intptr_t)aux->a_v, argv[0]) != 0) {
			printf("FAIL: AT_SUN_EXECNAME is \"%s\", argv[0] is "
			    "\"%s\"\n", (const char *)(intptr_t)aux->a_v,
			    argv[0]);
			return 1;
		}
		return 0;
	}
	printf("FAIL: no AT_SUN_EXECNAME for %s\n", argv[0]);
	return 1;
}
