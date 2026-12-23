# Elliptic curves, for the signatures.

.include <bsd.init.mk>

LIB=		pkg_ecc

.PATH:		${PKGDIST}/external/libecc \
		${PKGDIST}/external/libecc/src/curves \
		${PKGDIST}/external/libecc/src/utils \
		${PKGDIST}/external/libecc/src/fp \
		${PKGDIST}/external/libecc/src/nn \
		${PKGDIST}/external/libecc/src/hash \
		${PKGDIST}/external/libecc/src/sig \
		${PKGDIST}/external/libecc/src/ecdh \
		${PKGDIST}/external/libecc/src/external_deps

SRCS=		pkg_libecc_rand.c \
		aff_pt.c \
		aff_pt_montgomery.c \
		ec_edwards.c \
		ec_montgomery.c \
		ec_params.c \
		ec_shortw.c \
		aff_pt_edwards.c \
		curves.c \
		prj_pt.c \
		print_curves.c \
		fp_add.c \
		fp.c \
		fp_montgomery.c \
		fp_mul.c \
		fp_mul_redc1.c \
		fp_pow.c \
		fp_rand.c \
		fp_sqrt.c \
		nn_add.c \
		nn.c \
		nn_div.c \
		nn_logical.c \
		nn_modinv.c \
		nn_mod_pow.c \
		nn_mul.c \
		nn_mul_redc1.c \
		nn_rand.c \
		utils.c \
		utils_rand.c \
		print_buf.c \
		print_fp.c \
		print_nn.c \
		hash_algs.c \
		sm3.c \
		streebog.c \
		ripemd160.c \
		belt-hash.c \
		hmac.c \
		bash224.c \
		bash256.c \
		bash384.c \
		bash512.c \
		bash.c \
		sha224.c \
		sha256.c \
		sha3-224.c \
		sha3-256.c \
		sha3-384.c \
		sha3-512.c \
		sha384.c \
		sha3.c \
		sha512-224.c \
		sha512-256.c \
		sha512.c \
		sha512_core.c \
		shake256.c \
		shake.c \
		decdsa.c \
		ecdsa.c \
		ecfsdsa.c \
		ecgdsa.c \
		eckcdsa.c \
		ecosdsa.c \
		ecrdsa.c \
		ecsdsa.c \
		eddsa.c \
		fuzzing_ecdsa.c \
		fuzzing_ecgdsa.c \
		fuzzing_ecrdsa.c \
		ecdsa_common.c \
		ecsdsa_common.c \
		sig_algs.c \
		sm2.c \
		bign_common.c \
		bign.c \
		dbign.c \
		bip0340.c \
		ec_key.c \
		print_keys.c \
		ecccdh.c \
		x25519_448.c \
		print.c

CPPFLAGS+=	-I${PKGDIST}/external/libecc/include -I${PKGDIST}/compat
CPPFLAGS+=	-DUSE_WARN_UNUSED_RET -DWITH_STDLIB
CPPFLAGS+=	-Dsha512_224_init=_libecc_sha512_224_init
CPPFLAGS+=	-Dsha512_256_init=_libecc_sha512_256_init
CFLAGS+=	-fno-builtin

.include <bsd.lib.mk>
