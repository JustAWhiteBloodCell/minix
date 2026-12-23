# Lua, for the scripts of packages.

.include <bsd.init.mk>

LIB=		pkg_lua

.PATH:		${PKGDIST}/external/lua/src

SRCS=		lapi.c \
		lcode.c \
		lctype.c \
		ldebug.c \
		ldo.c \
		ldump.c \
		lfunc.c \
		lgc.c \
		llex.c \
		lmem.c \
		lobject.c \
		lopcodes.c \
		lparser.c \
		lstate.c \
		lstring.c \
		ltable.c \
		ltm.c \
		lundump.c \
		lvm.c \
		lzio.c \
		lauxlib.c \
		lbaselib.c \
		lcorolib.c \
		ldblib.c \
		liolib.c \
		lmathlib.c \
		loslib.c \
		lstrlib.c \
		ltablib.c \
		lutf8lib.c \
		loadlib.c \
		linit.c

CPPFLAGS+=	-DLUA_USE_POSIX

.include <bsd.lib.mk>
