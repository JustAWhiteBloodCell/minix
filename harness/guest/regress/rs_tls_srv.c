/*
 * A test service for the exec of RS. RS starts it as a static program.
 * libc of a static program finds its TLS segment through the program
 * headers (AT_PHDR in the aux vector, dl_iterate_phdr(3)). Without AT_PHDR,
 * libc makes a TLS block of size 0, and the TLS variables of the service
 * are below the block, in memory that is not mapped.
 *
 * At start, the service checks the aux vector and a TLS variable, and
 * writes "ok" or the failures to the file that its first argument gives
 * (the file must exist and be writable for the service user).
 * Then it waits until RS stops it; exit(3) also uses TLS.
 */
#include <minix/drivers.h>
#include <sys/exec_elf.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

const AuxInfo *_dlauxinfo(void);

static __thread int tls_value = 0x5a5aa5a5;
static char result[256];

static void check(const char *title, int ok)
{
	if (!ok)
		snprintf(result + strlen(result), sizeof(result) - strlen(result),
		    "FAIL %s\n", title);
}

static int aux_has(int type)
{
	const AuxInfo *aux;

	for (aux = _dlauxinfo(); aux != NULL && aux->a_type != AT_NULL; aux++)
		if (aux->a_type == type)
			return 1;
	return 0;
}

static int sef_cb_init(int type, sef_init_info_t *info)
{
	return OK;
}

int main(int argc, char **argv)
{
	message m;
	int fd, status;

	sef_setcb_init_fresh(sef_cb_init);
	sef_startup();

	check("the aux vector has AT_PHDR", aux_has(AT_PHDR));
	check("the aux vector has AT_PHNUM", aux_has(AT_PHNUM));
	check("the aux vector has AT_PAGESZ", aux_has(AT_PAGESZ));
	check("a TLS variable has its initial value",
	    aux_has(AT_PHDR) && tls_value == 0x5a5aa5a5);
	if (result[0] == '\0')
		strcpy(result, "ok\n");

	if (argc < 2 || (fd = open(argv[1], O_WRONLY | O_TRUNC)) < 0)
		return 1;
	write(fd, result, strlen(result));
	close(fd);

	for (;;)
		sef_receive_status(ANY, &m, &status);
}
