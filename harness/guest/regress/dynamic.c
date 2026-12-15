/*
 * Check that exec maps the dynamic linker at the address that it gives in
 * AT_BASE. VFS asks VM to map each segment of the dynamic linker with
 * VM_VFS_MMAP. If a field of that message truncates the address, VM maps
 * the linker at another place and the program gets SIGSEGV at its first
 * instruction. On LP64 the linker is below the stack, above 4 GB.
 */
#include <sys/exec_elf.h>
#include <dlfcn.h>
#include <link.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

extern Elf_Dyn _DYNAMIC[];

/*
 * Find the load address of the dynamic linker in the list of images that it
 * gives to debuggers (DT_DEBUG). The linker computes this address from the
 * place where its code runs.
 */
static uintptr_t
find_linker(void)
{
	const struct r_debug *dbg = NULL;
	const struct link_map *map;
	const Elf_Dyn *dyn;
	size_t len;

	for (dyn = _DYNAMIC; dyn->d_tag != DT_NULL; dyn++) {
		if (dyn->d_tag == DT_DEBUG)
			dbg = (const struct r_debug *)dyn->d_un.d_ptr;
	}
	if (dbg == NULL)
		return 0;
	for (map = dbg->r_map; map != NULL; map = map->l_next) {
		len = map->l_name != NULL ? strlen(map->l_name) : 0;
		if (len >= 9 && strcmp(map->l_name + len - 9, "ld.elf_so") == 0)
			return (uintptr_t)map->l_addr;
	}
	return 0;
}

int
main(void)
{
	const AuxInfo *aux;
	uintptr_t base = 0, found;
	int ok;

	for (aux = _dlauxinfo(); aux != NULL && aux->a_type != AT_NULL; aux++) {
		if (aux->a_type == AT_BASE)
			base = (uintptr_t)aux->a_v;
	}
	found = find_linker();
	ok = base != 0 && found == base;
	printf("%s  the dynamic linker is at AT_BASE 0x%jx (found at 0x%jx)\n",
	    ok ? "PASS" : "FAIL", (uintmax_t)base, (uintmax_t)found);
#ifdef _LP64
	if (base <= UINT32_MAX) {
		printf("FAIL  the dynamic linker is above 4 GB\n");
		ok = 0;
	} else
		printf("PASS  the dynamic linker is above 4 GB\n");
#endif
	return !ok;
}
