/*
 * Check that minix_stack_fill(3) makes an empty aux vector.
 *
 * RS starts system services with a stack frame from minix_stack_fill(), and
 * does not fill in aux vector entries. libc reads the aux vector at start
 * (dl_iterate_phdr(3)), so the frame must not hold stale data there.
 *
 * The program exits with status 0 only if all checks pass.
 */
#include <sys/types.h>
#include <sys/exec.h>
#include <sys/exec_elf.h>
#include <lib.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;

static void check(const char *title, int ok)
{
	printf("%s  %s\n", ok ? "PASS" : "FAIL", title);
	failures += !ok;
}

int main(void)
{
	char *const argv[] = { "prog", "arg", NULL };
	char *const envp[] = { "A=1", "B=2", NULL };
	struct ps_strings *psp;
	AuxInfo *aux;
	size_t size = 0;
	char overflow = 0, *frame;
	int argc = 0, envc = 0, vsp, i, empty = 1;

	setvbuf(stdout, NULL, _IONBF, 0);

	minix_stack_params(argv[0], argv, envp, &size, &overflow, &argc,
	    &envc);
	check("frame size is computed", !overflow && size > 0);
	if ((frame = malloc(size)) == NULL)
		return 1;

	/* Stale data, as in memory that was used before. */
	memset(frame, 0xa5, size);
	minix_stack_fill(argv[0], argc, argv, envc, envp, size, frame, &vsp,
	    &psp);

	/* The layout: argc, argv[], NULL, envp[], NULL, aux vector. */
	aux = (AuxInfo *)(frame + sizeof(int) +
	    (argc + 1 + envc + 1) * sizeof(char *));
	for (i = 0; i < PMEF_AUXVECTORS; i++)
		empty &= (aux[i].a_type == AT_NULL && aux[i].a_v == 0);
	check("aux vector has only AT_NULL entries", empty);

	return failures != 0;
}
