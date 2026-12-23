/*
 * The configuration of pkg(8) for MINIX. It comes from the configure script of
 * pkg, which ran with the cross compiler. MINIX has the st_flags field of struct
 * stat, but no chflags(2): pkg does not use file flags.
 */

#ifndef _PKG_CONFIG_H_
#define _PKG_CONFIG_H_

#define DEFAULT_COMPRESSION TZS
#define HAVE_STATIC 1
#define HAVE_ARCHIVE_READ_OPEN 1
#define HAVE_ZLIBVERSION 1
#define HAVE_BZ2_BZREADOPEN 1
#define HAVE_LZMA_VERSION_STRING 1
#define HAVE_ARCHIVE_WRITE_ADD_FILTER_ZSTD 1
#define HAVE_ARC4RANDOM 1
#define HAVE_ARC4RANDOM_STIR 1
#define HAVE_CLOSEFROM 1
#define HAVE_FUNOPEN 1
#define HAVE_GETPROGNAME 1
#define HAVE_STRTONUM 1
#define HAVE___RES_SETSERVERS 1
#define HAVE_STRCHRNUL 1
#define HAVE_NEWLOCALE 1
#define HAVE_STRPTIME_L 1
#define HAVE_STRFTIME_L 1
#define HAVE_DECL_HUMANIZE_NUMBER 0
#define HAVE_FTS_OPEN 1
#define HAVE_DLCLOSE 1
#define HAVE_GELF_H 1
#define HAVE_LIBELF_H 1
#define HAVE_GELF_GETEHDR 1
#define HAVE_LIBELF 1

#endif /* _PKG_CONFIG_H_ */
