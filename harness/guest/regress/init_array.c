/*
 * The C run-time and the dynamic linker call the functions in .init_array
 * before main and the functions in .fini_array at exit, in static programs,
 * in dynamic programs and in shared libraries. Clang 13 puts the
 * constructors and destructors in these sections, not in .ctors and .dtors.
 *
 * The program puts the pointers in the sections explicitly, so that the test
 * does not depend on the compiler. With WITH_LIB, the program also uses
 * initarraylib.so, which has its own .init_array.
 *
 * Usage: init_array [fini-file]. The program writes "fini" to fini-file at
 * exit; the caller examines the file.
 */
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

static int ctors_run;	/* the constructor from .ctors ran */
static int array_run;	/* the function from .init_array ran */
static const char *fini_file;

static void
from_init_array(void)
{
	array_run++;
}

static void
from_fini_array(void)
{
	int fd;

	if (fini_file == NULL)
		return;
	fd = open(fini_file, O_WRONLY | O_CREAT | O_TRUNC, 0644);
	if (fd >= 0) {
		(void)write(fd, "fini\n", 5);
		(void)close(fd);
	}
}

static void
from_ctors(void)
{
	ctors_run++;
}

__attribute__((section(".init_array"), used))
static void (*init_ptr)(void) = from_init_array;
__attribute__((section(".fini_array"), used))
static void (*fini_ptr)(void) = from_fini_array;
__attribute__((section(".ctors"), used))
static void (*ctors_ptr)(void) = from_ctors;

#ifdef WITH_LIB
int initarraylib_count(void);
#endif

int
main(int argc, char *argv[])
{
	int fail = 0;

	if (array_run != 1) {
		printf("FAIL: the .init_array function ran %d times, not 1\n",
		    array_run);
		fail = 1;
	}
	if (ctors_run != 1) {
		printf("FAIL: the .ctors function ran %d times, not 1\n",
		    ctors_run);
		fail = 1;
	}
#ifdef WITH_LIB
	if (initarraylib_count() != 1) {
		printf("FAIL: the .init_array function of the shared library "
		    "ran %d times, not 1\n", initarraylib_count());
		fail = 1;
	}
#endif
	if (argc > 1)
		fini_file = argv[1];
	if (!fail)
		printf("PASS\n");
	return fail;
}
