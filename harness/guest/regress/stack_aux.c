/*
 * Check the stack frame that minix_stack_fill(3) makes for exec.
 *
 * The frame is: argc (one word), argv[], NULL, envp[], NULL, the aux
 * vector, the executable name, the strings, and struct ps_strings at the
 * end. Pointers in the frame are addresses in the new process (vsp is the
 * address of the frame there).
 *
 * The checks are true on all architectures. On LP64, argc takes 8 bytes:
 * a frame with an int-sized argc puts ps_argvstr 4 bytes too low, and the
 * strings overlap the aux vector.
 *
 * RS starts system services with a frame from minix_stack_fill(), and fills
 * in only some aux vector entries (rs_tls.sh checks them). libc reads the
 * aux vector at start (dl_iterate_phdr(3)), so the frame must not hold
 * stale data in the other entries.
 *
 * The program exits with status 0 only if all checks pass.
 */
#include <sys/types.h>
#include <sys/exec.h>
#include <sys/exec_elf.h>
#include <lib.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;

static void check(const char *title, int ok)
{
	printf("%s  %s\n", ok ? "PASS" : "FAIL", title);
	failures += !ok;
}

/* Convert an address in the new process to a pointer into the frame. */
static char *in_frame(char *frame, vir_bytes vsp, const void *addr)
{
	return frame + ((vir_bytes)addr - vsp);
}

int main(void)
{
	char *const argv[] = { "prog", "arg", NULL };
	char *const envp[] = { "A=1", "B=2", NULL };
	struct ps_strings *psp;
	AuxInfo *aux;
	size_t size = 0;
	char overflow = 0, *frame, *strings, **words;
	int argc = 0, envc = 0, i, ok, empty = 1;
	vir_bytes vsp;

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

	words = (char **)frame;
	check("argc takes the first word", (intptr_t)words[0] == argc);

	ok = 1;
	for (i = 0; i < argc; i++)
		ok &= strcmp(in_frame(frame, vsp, words[1 + i]), argv[i]) == 0;
	check("argv[] points to the argument strings",
	    ok && words[1 + argc] == NULL);

	ok = 1;
	for (i = 0; i < envc; i++)
		ok &= strcmp(in_frame(frame, vsp, words[2 + argc + i]),
		    envp[i]) == 0;
	check("envp[] points to the environment strings",
	    ok && words[2 + argc + envc] == NULL);

	check("ps_argvstr is the address of argv[]",
	    psp->ps_argvstr == (char **)(vsp + sizeof(char *)) &&
	    psp->ps_nargvstr == argc);
	check("ps_envstr is the address of envp[]",
	    psp->ps_envstr == psp->ps_argvstr + argc + 1 &&
	    psp->ps_nenvstr == envc);

	aux = (AuxInfo *)&words[2 + argc + envc + 1];
	for (i = 0; i < PMEF_AUXVECTORS; i++)
		empty &= (aux[i].a_type == AT_NULL && aux[i].a_v == 0);
	check("aux vector has only AT_NULL entries", empty);

	strings = in_frame(frame, vsp, words[1]);
	check("strings come after the aux vector and the executable name",
	    strings >= (char *)&aux[PMEF_AUXVECTORS] + PMEF_EXECNAMELEN1);
	check("ps_strings is in the frame",
	    (char *)psp >= strings && (char *)(psp + 1) <= frame + size);

	return failures != 0;
}
