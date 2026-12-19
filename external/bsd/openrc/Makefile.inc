# Settings for the libraries and programs of OpenRC.

.include <bsd.own.mk>

DIST:=			${.PARSEDIR}/dist
OPENRC_INCLUDE:=	${.PARSEDIR}/include
OPENRC_LIBEXECDIR=	/libexec/rc

WARNS?=		3

CPPFLAGS+=	-I${OPENRC_INCLUDE}
CPPFLAGS+=	-I${DIST}/src/shared -I${DIST}/src/librc -I${DIST}/src/libeinfo
CPPFLAGS+=	-DHAVE_STRLCPY
CFLAGS+=	-std=gnu99
# In GNU mode the compiler defines the macro "unix". OpenRC uses "unix"
# as a name of a structure member.
CPPFLAGS+=	-Uunix
# OpenRC sets structures to zero with "= {0}".
CWARNFLAGS.clang+=	-Wno-missing-braces -Wno-missing-field-initializers

LIBRC_OBJDIR!=		cd ${.PARSEDIR}/lib/librc && ${PRINTOBJDIR}
LIBEINFO_OBJDIR!=	cd ${.PARSEDIR}/lib/libeinfo && ${PRINTOBJDIR}
LIBSHARED_OBJDIR!=	cd ${.PARSEDIR}/lib/libshared && ${PRINTOBJDIR}
