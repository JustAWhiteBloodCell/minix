/*
 * Check thread-local storage (TLS) in one thread.
 *
 * The program prints one line for each check and exits with status 0 only
 * if all checks pass. Build it as a dynamic and as a static program. With
 * -DWITH_MODULE it also checks TLS in a shared object that it loads with
 * dlopen(3).
 *
 * A variable with an alignment of 64 bytes makes the alignment of the TLS
 * segment larger than a pointer. The linker gives each variable an offset
 * from the TLS pointer, with the block size rounded up to that alignment.
 * The TLS pointer must be a multiple of the alignment, else each offset
 * points to the wrong place.
 */
#include <sys/wait.h>
#include <dlfcn.h>
#include <lwp.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static __thread int counter = 42;
static __thread char zeroed[256];
__thread int shared_counter = 7;	/* not static: general-dynamic model */
static __thread char aligned_var[8] __attribute__((aligned(64))) = "aligned";

static int failures;

static void check(const char *title, int ok)
{
	printf("%s  %s\n", ok ? "PASS" : "FAIL", title);
	failures += !ok;
}

static int *shared_counter_addr(void)
{
	return &shared_counter;
}

int main(void)
{
	int i, nonzero = 0, status;
	pid_t pid;

	setvbuf(stdout, NULL, _IONBF, 0);

	check("TLS pointer is set", _lwp_getprivate() != NULL);
	check("TLS pointer is a multiple of the TLS segment alignment (64)",
	    ((uintptr_t)_lwp_getprivate() & 63) == 0);
	check("TLS pointer points to itself",
	    *(void **)_lwp_getprivate() == _lwp_getprivate());

	check("initialized TLS variable has its value", counter == 42);
	check("aligned TLS variable has its value and alignment",
	    ((uintptr_t)aligned_var & 63) == 0 &&
	    strcmp(aligned_var, "aligned") == 0);
	counter++;
	check("TLS variable changes", counter == 43);

	for (i = 0; i < (int)sizeof(zeroed); i++)
		nonzero |= zeroed[i];
	check("uninitialized TLS variable is zero", nonzero == 0);

	check("exported TLS variable has its value", *shared_counter_addr() == 7);

	pid = fork();
	if (pid == 0) {
		counter = 1000;
		_exit(counter == 1000 && _lwp_getprivate() != NULL ? 0 : 1);
	}
	waitpid(pid, &status, 0);
	check("child of fork has TLS",
	    WIFEXITED(status) && WEXITSTATUS(status) == 0);
	check("child of fork does not change TLS of parent", counter == 43);

#ifdef WITH_MODULE
	{
		void *module;
		int *(*get)(void);

		module = dlopen("./tlsmod.so", RTLD_NOW);
		check("module with TLS loads", module != NULL);
		if (module != NULL) {
			get = (int *(*)(void))dlsym(module, "tlsmod_get");
			check("TLS variable of module has its value",
			    get != NULL && *get() == 99);
			if (get != NULL) {
				++*get();
				check("TLS variable of module changes",
				    *get() == 100);
			}
		}
	}
#endif

	printf("%s\n", failures ? "FAILED" : "ALL PASSED");
	return failures ? 1 : 0;
}
