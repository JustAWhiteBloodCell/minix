# libzpool: the ZFS kernel module as a library for user programs. It has the
# pools and the datasets, but no files and directories.

LIB=	zpool

.include "../Makefile.inc"

ZSTDTOP=	${ZFSTOP}/module/zstd
.PATH:	${ZFSTOP}/lib/libzpool ${ZFSTOP}/module/zfs \
	${ZFSTOP}/module/zcommon ${ZFSTOP}/module/unicode \
	${ZFSTOP}/module/lua ${ZFSTOP}/module/os/linux/zfs ${ZSTDTOP} \
	${ZSTDTOP}/lib/common ${ZSTDTOP}/lib/compress \
	${ZSTDTOP}/lib/decompress

USER_SRCS=	arc_os.c kernel.c taskq.c util.c zfs_debug.c
ZFS_SRCS=	simd_stat.c zfeature_common.c zfs_comutil.c zfs_deleg.c \
	zfs_fletcher.c zfs_fletcher_superscalar.c \
	zfs_fletcher_superscalar4.c zfs_namecheck.c zfs_prop.c zfs_zstd.c \
	zpool_prop.c zprop_common.c abd.c abd_os.c aggsum.c arc.c \
	blake3_zfs.c blkptr.c bplist.c bpobj.c bptree.c bqueue.c btree.c \
	brt.c cityhash.c dbuf.c dbuf_stats.c ddt.c ddt_log.c ddt_stats.c \
	ddt_zap.c dmu.c dmu_diff.c dmu_direct.c dmu_object.c dmu_objset.c \
	dmu_recv.c dmu_redact.c dmu_send.c dmu_traverse.c dmu_tx.c \
	dmu_zfetch.c dnode.c dnode_sync.c dsl_bookmark.c dsl_dataset.c \
	dsl_deadlist.c dsl_deleg.c dsl_dir.c dsl_crypt.c dsl_pool.c \
	dsl_prop.c dsl_scan.c dsl_synctask.c dsl_destroy.c dsl_userhold.c \
	edonr_zfs.c fm.c gzip.c hkdf.c lzjb.c lz4.c lz4_zfs.c metaslab.c \
	mmp.c multilist.c objlist.c pathname.c range_tree.c refcount.c \
	rrwlock.c sa.c sha2_zfs.c skein_zfs.c spa.c spa_checkpoint.c \
	spa_config.c spa_errlog.c spa_history.c spa_log_spacemap.c \
	spa_misc.c spa_stats.c space_map.c space_reftree.c txg.c trace.c \
	uberblock.c unique.c vdev.c vdev_draid.c vdev_draid_rand.c \
	vdev_file.c vdev_indirect_births.c vdev_indirect.c \
	vdev_indirect_mapping.c vdev_initialize.c vdev_label.c \
	vdev_label_os.c vdev_mirror.c vdev_missing.c vdev_queue.c \
	vdev_raidz.c vdev_raidz_math_avx2.c vdev_raidz_math_avx512bw.c \
	vdev_raidz_math_avx512f.c vdev_raidz_math.c vdev_raidz_math_scalar.c \
	vdev_rebuild.c vdev_removal.c vdev_root.c vdev_trim.c zap.c \
	zap_leaf.c zap_micro.c zcp.c zcp_get.c zcp_global.c zcp_iter.c \
	zcp_set.c zcp_synctask.c zfeature.c zfs_byteswap.c zfs_chksum.c \
	zfs_crrd.c zfs_debug_common.c zfs_fm.c zfs_fuid.c zfs_sa.c \
	zfs_znode.c zfs_racct.c zfs_ratelimit.c zfs_rlock.c zil.c zio.c \
	zio_checksum.c zio_compress.c zio_crypt.c zio_inject.c zle.c \
	zrlock.c zthr.c
X86_SRCS=	vdev_raidz_math_sse2.c vdev_raidz_math_ssse3.c zfs_fletcher_intel.c \
	zfs_fletcher_sse.c zfs_fletcher_avx512.c
ZSTD_SRCS=	entropy_common.c error_private.c fse_compress.c fse_decompress.c \
	hist.c huf_compress.c huf_decompress.c pool.c xxhash.c zstd_common.c \
	zstd_compress.c zstd_compress_literals.c zstd_compress_sequences.c \
	zstd_compress_superblock.c zstd_ddict.c zstd_decompress.c \
	zstd_decompress_block.c zstd_double_fast.c zstd_fast.c zstd_lazy.c \
	zstd_ldm.c zstd_opt.c
LUA_SRCS=	lapi.c lauxlib.c lbaselib.c lcode.c lcompat.c lcorolib.c lctype.c \
	ldebug.c ldo.c lfunc.c lgc.c llex.c lmem.c lobject.c lopcodes.c \
	lparser.c lstate.c lstring.c lstrlib.c ltable.c ltablib.c ltm.c \
	lvm.c lzio.c
SRCS=	${USER_SRCS} ${ZFS_SRCS} ${X86_SRCS} ${ZSTD_SRCS} ${LUA_SRCS} \
	u8_textprep.c

CPPFLAGS+=	-DLIB_ZPOOL_BUILD -DZFS_DEBUG -DDEBUG=1

CPPFLAGS.zfs_zstd.c+=	-I${ZSTDTOP}/lib -I${ZSTDTOP}/lib/common \
			-idirafter ${ZSTDTOP}/include
# include/ has a <stdlib.h> without malloc() for the files of Zstandard only.
.for f in ${ZSTD_SRCS}
CPPFLAGS.${f}+=		-I${ZSTDTOP}/include -I${ZSTDTOP}/lib \
			-I${ZSTDTOP}/lib/common
COPTS.${f}+=		-fno-tree-vectorize
.endfor

.include <bsd.lib.mk>
