#	MINIX: libffi for amd64.

.include <bsd.own.mk>

FFISRC=		${NETBSDSRCDIR}/external/mit/libffi
DIST=		${FFISRC}/dist

# The sources are not in the tree. fetch.sh gets them. Fetch them while
# make reads the makefile, because .PATH ignores a directory that does not
# exist yet.
.if !exists(${DIST}/configure) && !make(clean) && !make(cleandir)
_FFI_FETCH!=	cd ${FFISRC} && ${HOST_SH} ./fetch.sh >&2; echo $$?
.if ${_FFI_FETCH} != "0"
.error fetch.sh failed: the libffi sources are not available
.endif
.endif

LIB=	ffi

.PATH:	${DIST}/src ${DIST}/src/x86

SRCS=	prep_cif.c types.c raw_api.c java_raw_api.c closures.c tramp.c \
	ffi64.c unix64.S ffiw64.c win64.S

# fficonfig.h and ffi.h come from a configure run of libffi on MINIX-CS
# (amd64).
CPPFLAGS+=	-I${FFISRC}/include -I${DIST}/include -I${DIST}/src/x86 \
		-I${DIST}/src

INCS=		ffi.h ffitarget.h
INCSDIR=	/usr/include
.PATH:	${FFISRC}/include

FILES=		libffi.pc
FILESDIR=	/usr/lib/pkgconfig

WARNS=		0
NOGCCERROR=	yes
NOCLANGERROR=	yes

.include <bsd.lib.mk>
