# The DRM core of drm-kmod (the Linux DRM subsystem of FreeBSD), for
# graphics driver processes (docs/drm.md). The library has the DRM core,
# the DRM scheduler, the display helpers, TTM, dma-buf and the video helpers of
# drm-kmod, compiled as Linux code on LinuxKPI (liblinuxkpi) and the
# FreeBSD driver shim (libfbsdkpi).
#
# Programs that use the library link with
# -ldrmkpi -llinuxkpi -lfbsdkpi -lchardriver -lsys -lpthread.

FBSD=	${NETBSDSRCDIR}/sys/external/freebsd/sys
LKPI=	${FBSD}/compat/linuxkpi
DRMKMOD= ${NETBSDSRCDIR}/sys/external/drm-kmod
DRM=	${DRMKMOD}/drivers/gpu/drm

LIB=	drmkpi

.PATH:	${DRM} ${DRM}/display ${DRM}/scheduler ${DRM}/ttm \
	${DRMKMOD}/drivers/gpu ${DRMKMOD}/drivers/dma-buf \
	${DRMKMOD}/drivers/video

# The DRM core (drm-kmod drm/Makefile), with the fbdev emulation for the
# consoles of TTY (drm_console.c) in place of the FreeBSD console (vt), and
# without debugfs.
DRM_SRCS=	drm_aperture.c drm_atomic.c drm_atomic_helper.c \
		drm_atomic_state_helper.c drm_atomic_uapi.c drm_auth.c \
		drm_blend.c drm_bridge.c drm_buddy.c drm_cache.c drm_client.c \
		drm_client_modeset.c drm_color_mgmt.c drm_connector.c \
		drm_crtc.c drm_crtc_helper.c drm_damage_helper.c drm_draw.c \
		drm_drv.c drm_dumb_buffers.c drm_edid.c drm_eld.c drm_fb_helper.c \
		drm_displayid.c drm_encoder.c drm_exec.c drm_file.c \
		drm_flip_work.c drm_fourcc.c drm_framebuffer.c drm_gem.c \
		drm_gem_atomic_helper.c drm_gem_framebuffer_helper.c \
		drm_gpuvm.c drm_hdmi_state_helper.c drm_ioctl.c drm_lease.c \
		drm_managed.c drm_mipi_dsi.c drm_mm.c drm_modes.c \
		drm_mode_config.c drm_mode_object.c drm_modeset_lock.c \
		drm_modeset_helper.c drm_os_freebsd.c drm_panel.c \
		drm_panel_backlight_quirks.c drm_panel_orientation_quirks.c \
		drm_pci.c drm_plane.c drm_plane_helper.c drm_print.c \
		drm_prime.c drm_probe_helper.c drm_property.c drm_rect.c \
		drm_self_refresh_helper.c drm_suballoc.c drm_syncobj.c \
		drm_sysctl_freebsd.c drm_sysfs.c drm_vblank.c \
		drm_vblank_work.c drm_vma_manager.c drm_writeback.c
# The DRM scheduler and the display helpers.
DRM_SRCS+=	sched_main.c sched_fence.c sched_entity.c \
		drm_scdc_helper.c drm_display_helper_mod.c \
		drm_dp_dual_mode_helper.c drm_dp_mst_topology.c \
		drm_dp_helper.c drm_dsc_helper.c drm_hdcp_helper.c \
		drm_hdmi_helper.c drm_dp_tunnel.c
# dma-buf and the video helpers (drm-kmod dmabuf/ and linuxkpi_video/).
DRM_SRCS+=	dma-buf-kmod.c dma-buf.c dma-fence-array.c dma-fence-chain.c \
		dma-fence-unwrap.c dma-fence.c dma-resv.c sync_file.c \
		hdmi.c video_kmod.c aperture.c cmdline.c
# The memory manager TTM (drm-kmod ttm/Makefile, without AGP) and the
# buddy allocator of GPU memory.
DRM_SRCS+=	ttm_bo.c ttm_bo_util.c ttm_bo_vm.c ttm_execbuf_util.c \
		ttm_module.c ttm_pool.c ttm_device.c ttm_sys_manager.c \
		ttm_range_manager.c ttm_resource.c ttm_tt.c \
		drm_gem_ttm_helper.c buddy.c
# The parts of MINIX-CS.
DRM_SRCS+=	drm_console.c drm_minix.c

SRCS=		${DRM_SRCS}

# The flags for drm-kmod code: the LinuxKPI flags (liblinuxkpi) with the
# configuration of drm-kmod (include/drmkpi_config.h) and the include
# directories of drm-kmod.
FBSDKPI_INCDIR=	${DESTDIR}/usr/include/fbsdkpi
DRMKPI_CPPFLAGS= -nostdinc -ffreestanding -D__FreeBSD__=15 -D_KERNEL \
		-DKLD_MODULE -DINVARIANT_SUPPORT \
		-include ${FBSDKPI_INCDIR}/fbsdkpi_rename.h \
		-I${.CURDIR}/include \
		-I${DRMKMOD}/linuxkpi/gplv2/include \
		-I${DRMKMOD}/linuxkpi/bsd/include \
		-I${LKPI}/common/include -I${LKPI}/dummy/include \
		-include ${LKPI}/common/include/linux/kconfig.h \
		-include ${LKPI}/common/include/linux/compiler_types.h \
		-include ${.CURDIR}/include/drmkpi_config.h \
		-I${DRM} -I${DRMKMOD}/include -I${DRMKMOD}/include/drm \
		-I${DRMKMOD}/include/uapi -I${DRMKMOD}/drivers/gpu \
		-I${FBSDKPI_INCDIR} -I${FBSD} \
		'-DKBUILD_MODNAME="drm"' '-DLINUXKPI_PARAM_PREFIX=drm_' \
		-DDRM_SYSCTL_PARAM_PREFIX=_dri
CPPFLAGS+=	${DRMKPI_CPPFLAGS}
# Warnings in the drm-kmod files do not stop the build: these files are
# not changed for MINIX-CS.
COPTS+=		-Wno-error -Wno-format -Wno-gnu-pointer-arith -Wno-pointer-sign \
		-Wno-cast-qual -Wno-missing-prototypes

# The headers for DRM drivers, in /usr/include/fbsdkpi/drm-kmod with their
# paths in drm-kmod. A driver compiles with the include directories of
# DRMKPI_CPPFLAGS below that directory. drm_os_freebsd.h is in include/drm:
# drm-kmod finds it as <drm/drm_os_freebsd.h> in drivers/gpu.
DRMKPI_INCSDIR=	/usr/include/fbsdkpi/drm-kmod
DRM_HDRS!=	sed -n 's,^\(include/.*\.h\)$$,\1,p; s,^\(linuxkpi/.*/include/.*\.h\)$$,\1,p' \
		    ${DRMKMOD}/FILES
.for h in ${DRM_HDRS}
INCS+=		${DRMKMOD}/${h}
INCSDIR_${DRMKMOD:C,/,_,g}_${h:C,/,_,g}= ${DRMKPI_INCSDIR}/${h:H}
INCSNAME_${DRMKMOD:C,/,_,g}_${h:C,/,_,g}= ${h:T}
.endfor
INCS+=		${DRM}/drm_os_freebsd.h
INCSDIR_${DRM:C,/,_,g}_drm_os_freebsd.h= ${DRMKPI_INCSDIR}/include/drm
INCSNAME_${DRM:C,/,_,g}_drm_os_freebsd.h= drm_os_freebsd.h
INCS+=		include/drmkpi_config.h include/drmkpi.h
INCSDIR_include_drmkpi_config.h= ${DRMKPI_INCSDIR}
INCSNAME_include_drmkpi_config.h= drmkpi_config.h
INCSDIR_include_drmkpi.h= ${DRMKPI_INCSDIR}
INCSNAME_include_drmkpi.h= drmkpi.h
INCSDIR=	${DRMKPI_INCSDIR}

.include <bsd.lib.mk>
