/*
 * Check that a constructor can use the kernel information page. In a
 * static program, the constructors of libraries and of the program can run
 * before the constructor of libc that gets the page; get_minix_kerninfo()
 * must get the page itself then.
 */
#define _MINIX_SYSTEM	1

#include <lib.h>
#include <stdio.h>

static struct minix_kerninfo *early;

__attribute__((constructor(101))) static void
first(void)
{

	early = get_minix_kerninfo();
}

int
main(void)
{
	int ok;

	ok = early != NULL && early->kerninfo_magic == KERNINFO_MAGIC;
	printf("%s  a constructor gets the kernel information page\n",
	    ok ? "PASS" : "FAIL");
	return !ok;
}
