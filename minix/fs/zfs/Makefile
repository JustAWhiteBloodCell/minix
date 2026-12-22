# The ZFS service (docs/zfs.md): the FreeBSD kernel module of OpenZFS on
# libfbsdvfs and libfbsdkpi.
.include <bsd.own.mk>
.include "${NETBSDSRCDIR}/minix/lib/libfbsdvfs/fbsdvfs.mk"

PROG=	zfs_service
PROGNAME=	zfs
NOMAN=	yes
# The program is large: it goes to /usr, not to the small root file system.
BINDIR=	/usr/service

FILES=		zfs.conf
FILESNAME=	zfs
FILESDIR=	/etc/system.conf.d

ZFSTOP=	${NETBSDSRCDIR}/external/cddl/openzfs/dist
ZFSMOD=	${ZFSTOP}/module

# os/freebsd/zfs comes before zfs: the two directories have a hkdf.c.
.for d in avl icp/algs/blake3 icp/algs/edonr icp/algs/sha2 \
	icp/asm-x86_64/blake3 icp/asm-x86_64/sha2 lua lua/setjmp nvpair \
	os/freebsd/spl os/freebsd/zfs unicode zcommon zfs zstd \
	zstd/lib/common zstd/lib/compress zstd/lib/decompress
.PATH:	${ZFSMOD}/${d}
.endfor
.PATH:	${FBSD}/crypto/sha2 ${FBSD}/crypto/skein ${FBSD}/kern ${FBSD}/xdr

# The files of OpenZFS, by directory. These files of the FreeBSD module are
# not here: spl_kstat.c (kstat.c), spl_dtrace.c, vdev_geom.c (vdev_minix.c),
# zfs_file_os.c (file.c) and zvol_os.c (zvol_minix.c).
# module/avl
ZFS_AVL=	avl.c
# module/icp/algs/edonr
ZFS_EDONR=	edonr.c
# module/icp/algs/blake3
ZFS_BLAKE3=	blake3.c blake3_generic.c blake3_impl.c
# module/icp/algs/sha2
ZFS_SHA2=	sha256_impl.c sha2_generic.c sha512_impl.c
# module/lua
ZFS_LUA=	lapi.c lauxlib.c lbaselib.c lcode.c lcompat.c lcorolib.c \
		lctype.c ldebug.c ldo.c lfunc.c lgc.c llex.c lmem.c \
		lobject.c lopcodes.c lparser.c lstate.c lstring.c lstrlib.c \
		ltable.c ltablib.c ltm.c lvm.c lzio.c
# module/nvpair
ZFS_NVPAIR=	fnvpair.c nvpair.c nvpair_alloc_fixed.c nvpair_alloc_spl.c
# module/os/freebsd/spl
ZFS_SPL=	acl_common.c callb.c list.c spl_acl.c spl_atomic.c \
		spl_cmn_err.c spl_kmem.c spl_misc.c spl_policy.c \
		spl_procfs_list.c spl_string.c spl_sunddi.c spl_sysevent.c \
		spl_taskq.c spl_uio.c spl_vfs.c spl_vm.c spl_zlib.c \
		spl_zone.c
# module/os/freebsd/zfs
ZFS_OS=	abd_os.c arc_os.c crypto_os.c dmu_os.c event_os.c hkdf.c \
		kmod_core.c spa_os.c sysctl_os.c vdev_label_os.c zfs_acl.c \
		zfs_ctldir.c zfs_debug.c zfs_dir.c zfs_ioctl_compat.c \
		zfs_ioctl_os.c zfs_racct.c zfs_vfsops.c zfs_vnops_os.c \
		zfs_znode_os.c zio_crypt.c
# module/zfs
ZFS_CORE=	abd.c aggsum.c arc.c blake3_zfs.c blkptr.c bplist.c bpobj.c \
		bptree.c bqueue.c brt.c btree.c dataset_kstats.c dbuf.c \
		dbuf_stats.c ddt.c ddt_log.c ddt_stats.c ddt_zap.c dmu.c \
		dmu_diff.c dmu_direct.c dmu_object.c dmu_objset.c dmu_recv.c \
		dmu_redact.c dmu_send.c dmu_traverse.c dmu_tx.c dmu_zfetch.c \
		dnode.c dnode_sync.c dsl_bookmark.c dsl_crypt.c \
		dsl_dataset.c dsl_deadlist.c dsl_deleg.c dsl_destroy.c \
		dsl_dir.c dsl_pool.c dsl_prop.c dsl_scan.c dsl_synctask.c \
		dsl_userhold.c edonr_zfs.c fm.c gzip.c lz4.c lz4_zfs.c \
		lzjb.c metaslab.c mmp.c multilist.c objlist.c pathname.c \
		range_tree.c refcount.c rrwlock.c sa.c sha2_zfs.c \
		skein_zfs.c spa.c spa_checkpoint.c spa_config.c spa_errlog.c \
		spa_history.c spa_log_spacemap.c spa_misc.c spa_stats.c \
		space_map.c space_reftree.c txg.c uberblock.c unique.c \
		vdev.c vdev_draid.c vdev_draid_rand.c vdev_file.c \
		vdev_indirect.c vdev_indirect_births.c \
		vdev_indirect_mapping.c vdev_initialize.c vdev_label.c \
		vdev_mirror.c vdev_missing.c vdev_queue.c vdev_raidz.c \
		vdev_raidz_math.c vdev_raidz_math_avx2.c \
		vdev_raidz_math_avx512bw.c vdev_raidz_math_avx512f.c \
		vdev_raidz_math_scalar.c vdev_raidz_math_sse2.c \
		vdev_raidz_math_ssse3.c vdev_rebuild.c vdev_removal.c \
		vdev_root.c vdev_trim.c zap.c zap_leaf.c zap_micro.c zcp.c \
		zcp_get.c zcp_global.c zcp_iter.c zcp_set.c zcp_synctask.c \
		zfeature.c zfs_byteswap.c zfs_chksum.c zfs_crrd.c zfs_fm.c \
		zfs_fuid.c zfs_impl.c zfs_ioctl.c zfs_log.c zfs_onexit.c \
		zfs_quota.c zfs_ratelimit.c zfs_replay.c zfs_rlock.c \
		zfs_sa.c zfs_vnops.c zfs_znode.c zil.c zio.c zio_checksum.c \
		zio_compress.c zio_inject.c zle.c zrlock.c zthr.c zvol.c
# module/unicode
ZFS_UNICODE=	u8_textprep.c
# module/zcommon
ZFS_COMMON=	cityhash.c zfeature_common.c zfs_comutil.c zfs_deleg.c \
		zfs_fletcher.c zfs_fletcher_avx512.c zfs_fletcher_intel.c \
		zfs_fletcher_sse.c zfs_fletcher_superscalar.c \
		zfs_fletcher_superscalar4.c zfs_namecheck.c zfs_prop.c \
		zfs_valstr.c zpool_prop.c zprop_common.c
# module/zstd
ZFS_ZSTD=	zfs_zstd.c
# module/zstd/lib/common
ZFS_ZSTD_COMMON=	entropy_common.c error_private.c fse_decompress.c pool.c \
		xxhash.c zstd_common.c
# module/zstd/lib/compress
ZFS_ZSTD_COMPRESS=	fse_compress.c hist.c huf_compress.c zstd_compress.c \
		zstd_compress_literals.c zstd_compress_sequences.c \
		zstd_compress_superblock.c zstd_double_fast.c zstd_fast.c \
		zstd_lazy.c zstd_ldm.c zstd_opt.c
# module/zstd/lib/decompress
ZFS_ZSTD_DECOMPRESS=	huf_decompress.c zstd_ddict.c zstd_decompress.c \
		zstd_decompress_block.c
ZFS_ASM=	blake3_avx2.S blake3_avx512.S blake3_sse2.S blake3_sse41.S \
		setjmp_x86_64.S sha256-x86_64.S sha512-x86_64.S
ZFS_SRCS=	${ZFS_AVL} ${ZFS_EDONR} ${ZFS_BLAKE3} ${ZFS_SHA2} ${ZFS_LUA} \
		${ZFS_NVPAIR} ${ZFS_SPL} ${ZFS_OS} ${ZFS_CORE} ${ZFS_UNICODE} \
		${ZFS_COMMON} ${ZFS_ZSTD_ALL}
ZFS_ZSTD_ALL=	${ZFS_ZSTD} ${ZFS_ZSTD_COMMON} ${ZFS_ZSTD_COMPRESS} \
		${ZFS_ZSTD_DECOMPRESS}
# Files of the FreeBSD kernel.
FBSD_SRCS=	kern_osd.c sha512c.c skein.c skein_block.c subr_acl_nfs4.c \
		xdr.c xdr_array.c xdr_mem.c
# The FreeBSD part of the service, and the host part.
SHIM_SRCS=	compat.c crypto.c file.c kstat.c vdev_minix.c zvol_minix.c
HOST_SRCS=	host.c main.c

SRCS=		${HOST_SRCS} ${SHIM_SRCS} ${FBSD_SRCS} ${ZFS_SRCS} ${ZFS_ASM}

ZFS_CPPFLAGS=	-I${.CURDIR}/include -I${.CURDIR} \
		-I${ZFSTOP}/include -I${ZFSTOP}/include/os/freebsd \
		-I${ZFSTOP}/include/os/freebsd/spl \
		-I${ZFSTOP}/include/os/freebsd/zfs \
		-I${ZFSMOD}/icp/include -I${ZFSTOP}/freebsd \
		${FBSDVFS_CPPFLAGS} \
		-include ${ZFSTOP}/include/os/freebsd/spl/sys/ccompile.h \
		-include ${ZFSTOP}/freebsd/zfs_config.h \
		-D__KERNEL__ -D__KERNEL -DBUILDING_ZFS -DFREEBSD_NAMECACHE \
		-DHAVE_UIO_ZEROCOPY -DWITHOUT_NETDUMP -DBITS_PER_LONG=64 \
		-D_SYS_CONDVAR_H_ -D_SYS_VMEM_H_ -D__x86_64
# The C library has functions with these names and a different interface.
ZFS_CPPFLAGS+=	-Dsetjmp=zfs_setjmp -Dlongjmp=zfs_longjmp

.for f in ${ZFS_SRCS} ${ZFS_ASM} file.c vdev_minix.c zvol_minix.c kstat.c
CPPFLAGS.${f}+=	${ZFS_CPPFLAGS}
.endfor
.for f in ${FBSD_SRCS} compat.c crypto.c
CPPFLAGS.${f}+=	-I${.CURDIR}/include -I${.CURDIR} ${FBSDVFS_CPPFLAGS}
.endfor
CPPFLAGS.host.c+=	-I${NETBSDSRCDIR}/minix
.for f in ${ZFS_ASM}
CPPFLAGS.${f}+=	-DLOCORE
.endfor
.for f in ${ZFS_LUA}
CPPFLAGS.${f}+=	-I${ZFSTOP}/include/sys/lua
.endfor
.for f in ${ZFS_ZSTD_ALL}
CPPFLAGS.${f}+=	-I${ZFSMOD}/zstd/include -I${ZFSMOD}/zstd/lib \
		-I${ZFSMOD}/zstd/lib/common
.endfor
CPPFLAGS.compat.c+=	-I${NETBSDSRCDIR}/minix/lib/libfbsdvfs
CPPFLAGS.xxhash.c+=	-include ${FBSD}/sys/_null.h
CPPFLAGS.spl_kmem.c+=	-Dcalloc=zfs_calloc
CPPFLAGS.nvpair.c+=	-DHAVE_RPC_TYPES

# These files are not changed for MINIX-CS: their warnings do not stop the
# build. A pointer from a function without a declaration loses its upper 32
# bits.
.for f in ${ZFS_SRCS} ${FBSD_SRCS}
COPTS.${f}+=	-std=gnu99 -Wno-everything \
		-Werror=implicit-function-declaration -Werror=int-conversion
.endfor
.for f in ${SHIM_SRCS}
COPTS.${f}+=	-std=gnu99 -Wno-everything -Wno-error
.endfor

DPADD+=	${LIBFBSDVFS} ${LIBFBSDKPI} ${LIBCHARDRIVER} ${LIBFSDRIVER} \
	${LIBBDEV} ${LIBSYS} ${LIBZ} ${LIBPTHREAD} ${LIBC}
LDADD+=	-Wl,--whole-archive -lfbsdvfs -Wl,--no-whole-archive -lfbsdkpi \
	-lchardriver -lfsdriver -lbdev -lsys -lz -lpthread -lc

.include <minix.service.mk>
