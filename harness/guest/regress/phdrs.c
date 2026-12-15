/*
 * Check that exec accepts a program whose program header table ends after
 * byte 512 of the file. libexec reads the table from the start of the file,
 * which VFS reads into a buffer. The table must fit in that buffer, not in
 * one disk sector. On LP64 a dynamic program with TLS has nine program
 * headers of 56 bytes after the ELF header of 64 bytes: the table ends at
 * byte 568. If exec refuses this program, the shell cannot run it.
 */
#include <sys/exec_elf.h>
#include <fcntl.h>
#include <stdio.h>
#include <unistd.h>

/* A TLS variable gives the program a PT_TLS header. */
static __thread int tls_value = 5;

static int failures;

static void
check(const char *what, int ok)
{
	printf("%s  %s\n", ok ? "PASS" : "FAIL", what);
	if (!ok)
		failures++;
}

int
main(int argc, char **argv)
{
	Elf_Ehdr eh;
	size_t end;
	int fd;

	(void)argc;
	printf("PASS  exec runs a program with a large program header "
	    "table\n");

	fd = open(argv[0], O_RDONLY);
	if (fd < 0 || read(fd, &eh, sizeof(eh)) != (ssize_t)sizeof(eh)) {
		check("read the ELF header of the program", 0);
		return 1;
	}
	close(fd);
	end = eh.e_phoff + (size_t)eh.e_phnum * eh.e_phentsize;
	printf("      %u program headers end at byte %zu\n",
	    (unsigned)eh.e_phnum, end);
#ifdef _LP64
	check("the program header table ends after byte 512", end > 512);
#endif
	check("the TLS variable has its value", tls_value == 5);
	return failures ? 1 : 0;
}
