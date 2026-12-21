/*
 * Make N page faults on new anonymous memory: map N pages and write one
 * byte to each page.
 *
 * The check "vmfaults" of dtrace.sh counts the sys_vmctl(2) kernel calls
 * of VM for these faults. A fault on a page that is not mapped adds a page
 * table entry and changes no entry that is present, thus VM needs one call:
 * VMCTL_CLEAR_PAGEFAULT, which lets the process run again. The root cause
 * of the issue: on SMP, VM stopped the processes of the address space
 * (VMCTL_VMINHIBIT_SET, then VMCTL_VMINHIBIT_CLEAR) for each change of the
 * page table, and on amd64 it called VMCTL_CLEARMAPCACHE, which does
 * nothing there. Each fault thus took four kernel calls of VM.
 */
#include <sys/mman.h>
#include <err.h>
#include <stdlib.h>
#include <unistd.h>

int
main(int argc, char **argv)
{
	int i, n = argc > 1 ? atoi(argv[1]) : 1000;
	long pg = sysconf(_SC_PAGESIZE);
	volatile char *p;

	p = mmap(NULL, (size_t)n * pg, PROT_READ | PROT_WRITE,
	    MAP_ANON | MAP_PRIVATE, -1, 0);
	if (p == MAP_FAILED)
		err(1, "mmap");
	for (i = 0; i < n; i++)
		p[(long)i * pg] = 1;
	return 0;
}
