# libicp: the checksums and the encryption of the kernel module.

LIB=	icp

.include "../Makefile.inc"

.PATH:	${ZFSTOP}/module/icp ${ZFSTOP}/module/zfs
.for d in algs/aes algs/blake3 algs/edonr algs/modes algs/sha2 algs/skein \
	api asm-x86_64/aes asm-x86_64/blake3 asm-x86_64/modes \
	asm-x86_64/sha2 core io spi
.PATH:	${ZFSTOP}/module/icp/${d}
.endfor

ICP_SRCS=	aeskey.c kcf_spi.c kcf_ctxops.c kcf_cipher.c kcf_mac.c \
	aes_impl_aesni.c aes_impl_generic.c aes_impl_x86-64.c aes_impl.c \
	aes_modes.c blake3.c blake3_generic.c blake3_impl.c edonr.c modes.c \
	gcm_generic.c gcm_pclmulqdq_impl.c gcm.c ccm.c sha2_generic.c \
	sha256_impl.c sha512_impl.c skein.c skein_block.c skein_iv.c \
	illumos-crypto.c aes.c sha2_mod.c kcf_sched.c kcf_prov_lib.c \
	kcf_callprov.c kcf_mech_tabs.c kcf_prov_tabs.c zfs_impl.c
ASM_SRCS=	aes_amd64.S aes_aesni.S gcm_pclmulqdq.S aesni-gcm-x86_64.S \
	aesni-gcm-avx2-vaes.S ghash-x86_64.S sha256-x86_64.S sha512-x86_64.S \
	blake3_avx2.S blake3_avx512.S blake3_sse2.S blake3_sse41.S
SRCS=	${ICP_SRCS} ${ASM_SRCS}

CPPFLAGS+=	-I${ZFSTOP}/module/icp
# libcrypto has other functions with these names.
.for f in aesni_gcm_decrypt aesni_gcm_encrypt gcm_ghash_avx gcm_gmult_avx \
	gcm_gmult_clmul
CPPFLAGS+=	-D${f}=icp_${f}
.endfor
CPPFLAGS+=	-D__amd64 -D_SYS_STACK_H -UHAVE_AES
.for f in ${ASM_SRCS}
CPPFLAGS.${f}+=	-DLOCORE
.endfor

.include <bsd.lib.mk>
