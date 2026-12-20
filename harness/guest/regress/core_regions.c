/*
 * A core file has all memory regions of the process, also when the
 * process has many regions.
 *
 * Root cause: VFS put at most 100 regions into a core file
 * (write_elf_core_file(), MAX_REGIONS), from the lowest address up. The
 * stack has the highest addresses, thus the core file of a process with
 * many regions (Xorg with its GEM mappings) had no stack, and GDB could not
 * find the place of the signal.
 *
 * The child maps 300 regions that VM cannot merge (with a gap between
 * them), writes a marker into a variable on its stack, and calls abort().
 * The parent reads the core file: it must have a PT_LOAD header for each
 * region, and the stack segment must hold the marker.
 *
 * The program writes a "FAIL:" line for each failure and exits with 1 if
 * a check fails.
 */
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <elf.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define NREGIONS	300
#define PAGE		4096
#define MARKER		0x636f72656d61726bULL	/* "coremark" */

static int failures;

#define FAIL(...) do { printf("FAIL: " __VA_ARGS__); failures++; } while (0)

static void
child(volatile uint64_t *marker)
{
	struct rlimit rl = { RLIM_INFINITY, RLIM_INFINITY };
	char *base, *p;
	int i;

	setrlimit(RLIMIT_CORE, &rl);
	/* Reserve the address space, then make regions with gaps. */
	base = mmap(NULL, 2 * NREGIONS * PAGE, PROT_READ | PROT_WRITE,
	    MAP_PRIVATE | MAP_ANON, -1, 0);
	if (base == MAP_FAILED)
		_exit(2);
	munmap(base, 2 * NREGIONS * PAGE);
	for (i = 0; i < NREGIONS; i++) {
		p = mmap(base + 2 * i * PAGE, PAGE, PROT_READ | PROT_WRITE,
		    MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1, 0);
		if (p == MAP_FAILED)
			_exit(3);
		p[0] = (char)i;
	}
	*marker = MARKER;
	abort();
}

int
main(void)
{
	volatile uint64_t marker = 0;
	char dir[64], core[96];
	Elf64_Ehdr eh;
	Elf64_Phdr ph;
	uint64_t addr = (uintptr_t)&marker, value;
	int fd, i, loads = 0, found = 0, status;
	pid_t pid;

	alarm(120);
	snprintf(dir, sizeof(dir), "/tmp/core_regions.%d", (int)getpid());
	if (mkdir(dir, 0755) != 0 || chdir(dir) != 0) {
		printf("FAIL: %s: %s\n", dir, strerror(errno));
		return 1;
	}
	if ((pid = fork()) == 0)
		child(&marker);
	if (waitpid(pid, &status, 0) != pid || !WIFSIGNALED(status) ||
	    WTERMSIG(status) != SIGABRT) {
		printf("FAIL: the child did not stop with SIGABRT (status "
		    "0x%x)\n", status);
		return 1;
	}
	snprintf(core, sizeof(core), "%s/core.%d", dir, (int)pid);
	if ((fd = open(core, O_RDONLY)) < 0) {
		printf("FAIL: no core file %s: %s\n", core, strerror(errno));
		return 1;
	}
	if (read(fd, &eh, sizeof(eh)) != sizeof(eh) ||
	    memcmp(eh.e_ident, ELFMAG, SELFMAG) != 0) {
		printf("FAIL: %s is not an ELF file\n", core);
		return 1;
	}
	for (i = 0; i < eh.e_phnum; i++) {
		if (pread(fd, &ph, sizeof(ph), eh.e_phoff + i * eh.e_phentsize)
		    != sizeof(ph)) {
			FAIL("cannot read program header %d\n", i);
			break;
		}
		if (ph.p_type != PT_LOAD)
			continue;
		loads++;
		if (addr >= ph.p_vaddr && addr + 8 <= ph.p_vaddr + ph.p_filesz) {
			found = 1;
			if (pread(fd, &value, 8, ph.p_offset + addr -
			    ph.p_vaddr) != 8)
				FAIL("cannot read the stack segment\n");
			else if (value != MARKER)
				FAIL("the stack segment has 0x%llx at 0x%llx, "
				    "not the marker\n", (unsigned long long)value,
				    (unsigned long long)addr);
		}
	}
	if (loads < NREGIONS)
		FAIL("the core file has %d memory segments; the process had "
		    "more than %d regions\n", loads, NREGIONS);
	if (!found)
		FAIL("the core file has no segment for the stack address "
		    "0x%llx\n", (unsigned long long)addr);
	close(fd);
	unlink(core);
	chdir("/");
	rmdir(dir);
	if (failures == 0)
		printf("ok: the core file has %d segments and the stack\n",
		    loads);
	return failures != 0;
}
