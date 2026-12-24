/*
 * dlclose_atexit_mod: the module of dlclose_atexit. Its constructor
 * registers a handler with atexit(3), as Mesa does in its DRI drivers.
 */
#include <stdlib.h>
#include <unistd.h>

static void
handler(void)
{
	static const char msg[] = "dlclose_atexit: the handler runs\n";

	write(1, msg, sizeof(msg) - 1);
}

__attribute__((constructor)) static void
init(void)
{
	atexit(handler);
}
