/*
 * ctors: the constructors of a FreeBSD program run, also when the program
 * has a second PT_NOTE segment, and a program linked at 0 (PIE) runs.
 * The harness builds it static, dynamic and PIE.
 *
 * Root cause: ld-elf.so.1 that maps the program itself (from AT_EXECFD)
 * reads only the last PT_NOTE segment. The note NT_FREEBSD_NOINIT_TAG,
 * which tells it to call the constructors of the program, is in the first
 * one. Qt programs have a second PT_NOTE segment (.note.qt.metadata):
 * the constructors of lxqt-panel did not run, and it found none of its
 * built-in plugins. VFS maps the program as the FreeBSD kernel does and
 * gives its program headers in AT_PHDR.
 *
 * The program checks that it has two PT_NOTE segments and that its
 * constructor ran. It writes a FAIL: line for each failure and exits with
 * status 1 if a check fails.
 */
#include <sys/types.h>

#include <elf.h>
#include <link.h>
#include <stdint.h>
#include <stdio.h>

/* A note of another vendor with an alignment of 8, in a PT_NOTE segment of
 * its own after the notes of FreeBSD, as the Qt metadata note.
 */
static const struct {
	uint32_t namesz, descsz, type;
	char name[8];
	uint64_t desc;
} other_note __attribute__((section(".note.other"), aligned(8), used)) = {
	5, 8, 0x74510001, "Test", 1
};

static int ctor_ran;

static void
ctor(void)
{
	ctor_ran = 1;
}

/* The constructor in .init_array, as the compilers of FreeBSD 15 put it
 * (the compiler of the harness puts a constructor in .ctors, which the
 * start code calls through _init).
 */
static void (*ctor_entry)(void) __attribute__((section(".init_array"), used)) =
    ctor;

static int
count_notes(struct dl_phdr_info *info, size_t size, void *arg)
{
	int i, *notes = arg;

	(void) size;
	for (i = 0; i < info->dlpi_phnum; i++)
		if (info->dlpi_phdr[i].p_type == PT_NOTE)
			(*notes)++;
	return 1;	/* only the program */
}

int
main(void)
{
	int notes = 0, fail = 0;

	dl_iterate_phdr(count_notes, &notes);
	if (notes != 2) {
		printf("FAIL: %d PT_NOTE segments, not 2\n", notes);
		fail = 1;
	}
	if (!ctor_ran) {
		printf("FAIL: the constructor did not run\n");
		fail = 1;
	}
	printf("ctors: constructor %d, PT_NOTE segments %d\n", ctor_ran,
	    notes);
	return fail;
}
