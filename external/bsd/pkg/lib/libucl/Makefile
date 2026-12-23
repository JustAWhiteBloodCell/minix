# The parser of the manifests and the configuration.

.include <bsd.init.mk>

LIB=		pkg_ucl

.PATH:		${PKGDIST}/external/libucl/src

SRCS=		ucl_emitter_streamline.c \
		ucl_emitter_utils.c \
		ucl_emitter.c \
		ucl_hash.c \
		ucl_msgpack.c \
		ucl_parser.c \
		ucl_schema.c \
		ucl_sexp.c \
		ucl_util.c

CPPFLAGS+=	-I${PKGDIST}/external/libucl/include -I${PKGDIST}/external/libucl/uthash
CPPFLAGS+=	-I${PKGDIST}/external/libucl/klib -I${PKGDIST}/external/libucl/src

.include <bsd.lib.mk>
