// <signal.h> and <unistd.h> both declare sys_siglist. In C++ both
// declarations must have C linkage, else the second declaration is an
// error. The program also uses the names, so it must link with libc.
#include <signal.h>
#include <unistd.h>
#include <stdio.h>
#include <string.h>

int
main()
{
	if (sys_nsig <= SIGINT || strcmp(sys_signame[SIGINT], "INT") != 0 ||
	    sys_siglist[SIGINT] == NULL) {
		printf("FAIL: sys_signame, sys_siglist or sys_nsig is wrong\n");
		return 1;
	}
	return 0;
}
