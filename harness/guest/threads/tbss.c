/*
 * Check the static TLS of a shared object that has only zero-initialized
 * TLS (.tbss). tbssmod.so gives the address of its variable through the
 * general-dynamic model (__tls_get_addr). tbssie.so gives the address
 * through the initial-exec model (a fixed offset from the thread pointer).
 * Both addresses must be the same, in the main thread and in a new thread.
 * If rtld does not put the block in the DTV of the thread, __tls_get_addr
 * allocates another block, and the two models use different memory.
 */
#include <pthread.h>
#include <stdio.h>

int *tbss_gd(void);
int *tbss_ie(void);

static int failures;

static void check_models(const char *title)
{
	int *gd = tbss_gd(), *ie = tbss_ie();
	int ok = gd == ie && *gd == 0;

	*ie = 5;
	ok = ok && *gd == 5;
	printf("%s  %s\n", ok ? "PASS" : "FAIL", title);
	if (!ok)
		failures++;
}

static void *thread_main(void *arg)
{
	check_models("a new thread sees one .tbss block through both models");
	return NULL;
}

int
main(void)
{
	pthread_t t;

	check_models("the main thread sees one .tbss block through both "
	    "models");
	pthread_create(&t, NULL, thread_main, NULL);
	pthread_join(t, NULL);
	return failures != 0;
}
