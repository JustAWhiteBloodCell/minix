/*
 * A core dump writes each memory segment at the offset that its program
 * header gives. A page that VFS cannot read (here a PROT_NONE page) is
 * written as zeros, so that the pages after it stay at their offsets.
 *
 * A child maps three pages, makes the middle page PROT_NONE, writes a
 * pattern to the third page and aborts. The parent reads the core file and
 * finds the pattern at the offset of the third page.
 */
#include <sys/types.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <sys/exec_elf.h>

#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define PATTERN 0x5a

#if defined(__x86_64__)
typedef Elf64_Ehdr Ehdr;
typedef Elf64_Phdr Phdr;
#else
typedef Elf32_Ehdr Ehdr;
typedef Elf32_Phdr Phdr;
#endif

int
main(void)
{
	long pg = sysconf(_SC_PAGESIZE);
	char path[64], *mem, *core, *third;
	struct stat st;
	pid_t pid;
	int fd, status, found = 0, i;
	Ehdr *eh;
	Phdr *ph;

	mem = mmap(NULL, 3 * pg, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE,
	    -1, 0);
	if (mem == MAP_FAILED) {
		perror("mmap");
		return 1;
	}
	third = mem + 2 * pg;

	pid = fork();
	if (pid == -1) {
		perror("fork");
		return 1;
	}
	if (pid == 0) {
		memset(mem, 1, 3 * pg);
		memset(third, PATTERN, pg);
		if (mprotect(mem + pg, pg, PROT_NONE) != 0)
			_exit(2);
		abort();
	}
	if (waitpid(pid, &status, 0) != pid || !WIFSIGNALED(status) ||
	    WTERMSIG(status) != SIGABRT) {
		printf("FAIL: the child did not end with SIGABRT\n");
		return 1;
	}
	snprintf(path, sizeof(path), "core.%d", (int)pid);
	if ((fd = open(path, O_RDONLY)) == -1 || fstat(fd, &st) == -1) {
		printf("FAIL: no core file %s\n", path);
		return 1;
	}
	core = malloc(st.st_size);
	if (core == NULL || read(fd, core, st.st_size) != st.st_size) {
		printf("FAIL: cannot read %s\n", path);
		return 1;
	}
	close(fd);
	unlink(path);

	eh = (Ehdr *)core;
	ph = (Phdr *)(core + eh->e_phoff);
	for (i = 0; i < eh->e_phnum; i++) {
		uintptr_t va = (uintptr_t)ph[i].p_vaddr;
		off_t off;

		if (ph[i].p_type != PT_LOAD)
			continue;
		if ((off_t)(ph[i].p_offset + ph[i].p_filesz) > st.st_size) {
			printf("FAIL: segment at 0x%jx ends at %jd, after the end "
			    "of the file (%jd)\n", (uintmax_t)va,
			    (intmax_t)(ph[i].p_offset + ph[i].p_filesz),
			    (intmax_t)st.st_size);
			return 1;
		}
		if ((uintptr_t)third < va ||
		    (uintptr_t)third + pg > va + ph[i].p_filesz)
			continue;
		off = ph[i].p_offset + ((uintptr_t)third - va);
		if (core[off] != PATTERN || core[off + pg - 1] != PATTERN) {
			printf("FAIL: the third page is not at its offset in the "
			    "core (byte 0x%02x)\n", (unsigned char)core[off]);
			return 1;
		}
		found = 1;
	}
	if (!found) {
		printf("FAIL: no segment of the core has the third page\n");
		return 1;
	}
	printf("PASS\n");
	return 0;
}
