/*
 * setlocale(3) loads a UTF-8 locale in a dynamic program.
 *
 * An LC_CTYPE file names its encoding, for example "UTF8". libc.so loads
 * the encoding module (/usr/lib/i18n/libUTF8.so.MAJOR) with
 * _citrus_load_module(), which finds the file and calls dlopen(3). libc.so
 * must be compiled with _I18N_DYNAMIC, and must look for the major version
 * of the installed modules. Otherwise _citrus_load_module() gives EINVAL,
 * setlocale() gives NULL, and all programs stay in a single-byte locale.
 *
 * The check calls the module loader first: that is the cause. Then it
 * checks the result that programs see: setlocale(), MB_CUR_MAX, mbrtowc(3)
 * and wcwidth(3).
 */
#include <errno.h>
#include <locale.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

/* The module loader of libc (lib/libc/citrus/citrus_module.c). */
int _citrus_load_module(void **, const char *);
void _citrus_unload_module(void *);

int
main(void)
{
	static const char han[] = "\xe4\xb8\xad";	/* U+4E2D in UTF-8 */
	const char *name;
	mbstate_t st;
	void *module = NULL;
	wchar_t wc;
	size_t n;
	int r, failures = 0;

	r = _citrus_load_module(&module, "UTF8");
	if (r != 0) {
		printf("FAIL: _citrus_load_module(\"UTF8\") gave %s\n",
		    strerror(r));
		failures++;
	} else
		_citrus_unload_module(module);

	name = setlocale(LC_CTYPE, "en_US.UTF-8");
	if (name == NULL) {
		printf("FAIL: setlocale(LC_CTYPE, \"en_US.UTF-8\") gave NULL\n");
		return 1;
	}
	if (MB_CUR_MAX != 6) {
		printf("FAIL: MB_CUR_MAX is %d, not 6\n", (int)MB_CUR_MAX);
		failures++;
	}
	memset(&st, 0, sizeof(st));
	n = mbrtowc(&wc, han, sizeof(han) - 1, &st);
	if (n != 3 || wc != 0x4e2d) {
		printf("FAIL: mbrtowc gave %zd and U+%04X, not 3 and U+4E2D\n",
		    (ssize_t)n, (unsigned)wc);
		failures++;
	}
	if (wcwidth(0x4e2d) != 2) {
		printf("FAIL: wcwidth(U+4E2D) is %d, not 2\n", wcwidth(0x4e2d));
		failures++;
	}
	if (failures == 0)
		printf("OK: %s\n", name);
	return failures != 0;
}
