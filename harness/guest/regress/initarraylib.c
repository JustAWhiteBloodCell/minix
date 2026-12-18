/*
 * A shared library with a function in .init_array, for init_array.c. The
 * dynamic linker must call the function when it loads the library.
 */
static int count;

static void
lib_init(void)
{
	count++;
}

__attribute__((section(".init_array"), used))
static void (*lib_init_ptr)(void) = lib_init;

int
initarraylib_count(void)
{
	return count;
}
