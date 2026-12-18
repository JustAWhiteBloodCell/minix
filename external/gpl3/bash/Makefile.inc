#	MINIX: common settings for the GNU bash reachover makefiles.

.if !defined(_BASH_MAKEFILE_INC_)
_BASH_MAKEFILE_INC_=1

.include <bsd.own.mk>

BASHSRC=	${NETBSDSRCDIR}/external/gpl3/bash
DIST=		${BASHSRC}/dist

# The sources are not in the tree. fetch.sh gets them. Fetch them while
# make reads the makefiles, because .PATH ignores a directory that does not
# exist yet.
.if !exists(${DIST}/configure) && !make(clean) && !make(cleandir)
_BASH_FETCH!=	cd ${BASHSRC} && SED=${TOOL_SED} ${HOST_SH} ./fetch.sh >&2; echo $$?
.if ${_BASH_FETCH} != "0"
.error fetch.sh failed: the bash sources are not available
.endif
.endif

# config.h, pathnames.h, version.h, signames.h and pipesize.h come from
# the configure run and the build of bash on MINIX-CS.
CPPFLAGS+=	-I${BASHSRC}/include -I${DIST} -I${DIST}/include \
		-I${DIST}/lib -I${DIST}/builtins
CPPFLAGS+=	-DHAVE_CONFIG_H -DSHELL
CPPFLAGS+=	-DLOCALEDIR=\"/usr/share/locale\" -DPACKAGE=\"bash\"

.if ${MACHINE_ARCH} == "x86_64"
BASH_HOSTTYPE=	x86_64
.else
BASH_HOSTTYPE=	${MACHINE_ARCH}
.endif
CPPFLAGS+=	-DPROGRAM=\"bash\" -DCONF_HOSTTYPE=\"${BASH_HOSTTYPE}\" \
		-DCONF_OSTYPE=\"minix\" -DCONF_VENDOR=\"unknown\" \
		-DCONF_MACHTYPE=\"${BASH_HOSTTYPE}-unknown-minix\"

# Programs that the build runs on the host to make sources.
HOST_BASHFLAGS=	-DCROSS_COMPILING -DHAVE_CONFIG_H -I${BASHSRC}/include \
		-I${DIST} -I${DIST}/include -I${DIST}/lib -I${DIST}/builtins

WARNS=		0
NOGCCERROR=	yes
NOCLANGERROR=	yes

.endif	# !defined(_BASH_MAKEFILE_INC_)
