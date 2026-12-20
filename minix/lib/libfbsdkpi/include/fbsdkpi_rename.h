/*
 * libfbsdkpi: the FreeBSD kernel functions that have the name of a libc
 * function, but different arguments or a different output (printf writes
 * to the console of the shim), get a different symbol name. The
 * compiler includes this file before each FreeBSD file (-include), thus the
 * FreeBSD code calls the functions of the shim and libc keeps its own
 * functions in the same process.
 */
#pragma redefine_extname malloc fbsd_malloc
#pragma redefine_extname free fbsd_free
#pragma redefine_extname realloc fbsd_realloc
#pragma redefine_extname reallocf fbsd_reallocf
#pragma redefine_extname strdup fbsd_strdup
#pragma redefine_extname strndup fbsd_strndup
#pragma redefine_extname asprintf fbsd_asprintf
#pragma redefine_extname vasprintf fbsd_vasprintf
#pragma redefine_extname printf fbsd_printf
#pragma redefine_extname vprintf fbsd_vprintf
#pragma redefine_extname snprintf fbsd_snprintf
#pragma redefine_extname vsnprintf fbsd_vsnprintf
#pragma redefine_extname log fbsd_log
#pragma redefine_extname random fbsd_random
#pragma redefine_extname panic fbsd_panic
#pragma redefine_extname vpanic fbsd_vpanic
