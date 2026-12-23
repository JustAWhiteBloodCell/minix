# zstd compression library. pkg(8) and libarchive(3) use it.

NOMAN=		# defined
NOLINT=		# defined

.include <bsd.own.mk>

LIB=		zstd
ZSTDDIR=	${NETBSDSRCDIR}/external/bsd/zstd/dist/lib

.PATH:		${ZSTDDIR} ${ZSTDDIR}/common ${ZSTDDIR}/compress \
		${ZSTDDIR}/decompress ${ZSTDDIR}/dictBuilder

# common
SRCS=		debug.c entropy_common.c error_private.c fse_decompress.c \
		pool.c threading.c xxhash.c zstd_common.c
# compress
SRCS+=		fse_compress.c hist.c huf_compress.c zstd_compress.c \
		zstd_compress_literals.c zstd_compress_sequences.c \
		zstd_compress_superblock.c zstd_double_fast.c zstd_fast.c \
		zstd_lazy.c zstd_ldm.c zstd_opt.c zstd_preSplit.c \
		zstdmt_compress.c
# decompress
SRCS+=		huf_decompress.c zstd_ddict.c zstd_decompress.c \
		zstd_decompress_block.c
# dictBuilder
SRCS+=		cover.c divsufsort.c fastcover.c zdict.c

INCS=		zstd.h zdict.h zstd_errors.h
INCSDIR=	/usr/include

# The C code replaces the assembler code of the Huffman decoder, which is
# written for the assembler of GCC and Clang on Linux.
CPPFLAGS+=	-DZSTD_DISABLE_ASM

.include <bsd.lib.mk>
