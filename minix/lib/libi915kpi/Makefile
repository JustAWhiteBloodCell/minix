# The i915 driver of drm-kmod (Intel graphics), for the i915 driver
# process (docs/device-model.md, L6.2). The library has the files of the
# i915kms module of drm-kmod (i915/Makefile), without debugfs, PXP, the
# error capture and the 32-bit ioctls, compiled on the DRM core (libdrmkpi)
# and LinuxKPI.
#
# Programs that use the library link with -li915kpi -ldrmkpi -llinuxkpi
# -lfbsdkpi -lchardriver -lsys -lpthread.

FBSD=	${NETBSDSRCDIR}/sys/external/freebsd/sys
LKPI=	${FBSD}/compat/linuxkpi
DRMKMOD= ${NETBSDSRCDIR}/sys/external/drm-kmod
DRM=	${DRMKMOD}/drivers/gpu/drm
I915=	${DRM}/i915

LIB=	i915kpi

.PATH:	${I915} ${I915}/display ${I915}/gem ${I915}/gt ${I915}/gt/uc \
	${I915}/soc

SRCS=	dvo_ch7017.c dvo_ch7xxx.c dvo_ivch.c dvo_ns2501.c \
		dvo_sil164.c dvo_tfp410.c g4x_dp.c g4x_hdmi.c \
		gen2_engine_cs.c gen6_engine_cs.c gen6_ppgtt.c \
		gen6_renderstate.c gen7_renderclear.c gen7_renderstate.c \
		gen8_engine_cs.c gen8_ppgtt.c gen8_renderstate.c \
		gen9_renderstate.c hsw_ips.c i915_active.c \
		i915_cmd_parser.c i915_config.c i915_deps.c i915_driver.c \
		i915_drm_client.c i915_gem_busy.c i915_gem.c \
		i915_gem_clflush.c i915_gem_context.c i915_gem_create.c \
		i915_gem_dmabuf.c i915_gem_domain.c i915_gem_evict.c \
		i915_gem_execbuffer.c i915_gem_gtt.c i915_gem_internal.c \
		i915_gem_lmem.c i915_gem_mman.c i915_gem_object.c \
		i915_gem_pages.c i915_gem_phys.c i915_gem_pm.c \
		i915_gem_region.c i915_gem_shmem.c i915_gem_shrinker.c \
		i915_gem_stolen.c i915_gem_throttle.c i915_gem_tiling.c \
		i915_gem_ttm.c i915_gem_ttm_move.c i915_gem_ttm_pm.c \
		i915_gem_userptr.c i915_gem_wait.c i915_gem_ww.c \
		i915_getparam.c i915_ioctl.c i915_irq.c i915_memcpy.c \
		i915_mitigations.c i915_mm.c i915_module.c i915_params.c \
		i915_pci.c i915_query.c i915_request.c i915_scatterlist.c \
		i915_scheduler.c i915_suspend.c i915_sw_fence.c \
		i915_sw_fence_work.c i915_switcheroo.c i915_syncmap.c \
		i915_sysfs.c i915_ttm_buddy_manager.c \
		i915_user_extensions.c i915_utils.c i915_vgpu.c i915_vma.c \
		i915_vma_resource.c i9xx_plane.c i9xx_wm.c icl_dsi.c \
		intel_acpi.c intel_alpm.c intel_atomic.c \
		intel_atomic_plane.c intel_audio.c intel_backlight.c \
		intel_bios.c intel_breadcrumbs.c intel_bw.c intel_cdclk.c \
		intel_clock_gating.c intel_color.c intel_combo_phy.c \
		intel_connector.c intel_context.c intel_context_sseu.c \
		intel_crt.c intel_crtc.c intel_crtc_state_dump.c \
		intel_cursor.c intel_cx0_phy.c intel_ddi_buf_trans.c \
		intel_ddi.c intel_device_info.c intel_display.c \
		intel_display_device.c intel_display_driver.c \
		intel_display_irq.c intel_display_params.c \
		intel_display_power.c intel_display_power_map.c \
		intel_display_power_well.c intel_display_reset.c \
		intel_display_rps.c intel_display_wa.c intel_dkl_phy.c \
		intel_dmc.c intel_dmc_wl.c intel_dp_aux_backlight.c \
		intel_dp_aux.c intel_dp.c intel_dp_hdcp.c intel_dpio_phy.c \
		intel_dp_link_training.c intel_dpll.c intel_dpll_mgr.c \
		intel_dp_mst.c intel_dpt.c intel_dpt_common.c \
		intel_dp_tunnel.c intel_dram.c intel_drrs.c \
		intel_dsb_buffer.c intel_dsb.c intel_dsi.c \
		intel_dsi_dcs_backlight.c intel_dsi_vbt.c intel_dvo.c \
		intel_encoder.c intel_engine_cs.c intel_engine_heartbeat.c \
		intel_engine_pm.c intel_engine_user.c \
		intel_execlists_submission.c intel_fb_bo.c intel_fb.c \
		intel_fbc.c intel_fbdev.c intel_fbdev_fb.c intel_fb_pin.c \
		intel_fdi.c \
		intel_fifo_underrun.c intel_freebsd.c intel_frontbuffer.c \
		intel_ggtt.c intel_ggtt_fencing.c intel_ggtt_gmch.c \
		intel_global_state.c intel_gmbus.c intel_gmch.c intel_gsc.c \
		intel_gsc_fw.c intel_gsc_proxy.c intel_gsc_uc.c \
		intel_gsc_uc_debugfs.c intel_gsc_uc_heci_cmd_submit.c \
		intel_gt_buffer_pool.c intel_gt.c intel_gt_ccs_mode.c \
		intel_gt_clock_utils.c intel_gt_irq.c intel_gt_mcr.c \
		intel_gt_pm.c intel_gt_pm_irq.c intel_gt_requests.c \
		intel_gt_sysfs.c intel_gt_sysfs_pm.c intel_gtt.c \
		intel_guc_ads.c intel_guc.c intel_guc_capture.c \
		intel_guc_ct.c intel_guc_fw.c intel_guc_hwconfig.c \
		intel_guc_log.c intel_guc_rc.c intel_guc_slpc.c \
		intel_guc_submission.c intel_hdcp.c intel_hdcp_gsc.c \
		intel_hdcp_gsc_message.c intel_hdmi.c intel_hotplug.c \
		intel_hotplug_irq.c intel_hti.c intel_huc.c intel_huc_fw.c \
		intel_link_bw.c intel_llc.c intel_load_detect.c intel_lrc.c \
		intel_lspcon.c intel_lvds.c intel_memory_region.c \
		intel_migrate.c intel_mocs.c intel_modeset_lock.c \
		intel_modeset_setup.c intel_modeset_verify.c \
		intel_opregion.c intel_overlay.c intel_panel.c intel_pch.c \
		intel_pch_display.c intel_pch_refclk.c intel_pcode.c \
		intel_plane_initial.c intel_pmdemand.c intel_ppgtt.c \
		intel_pps.c intel_psr.c intel_qp_tables.c intel_quirks.c \
		intel_rc6.c intel_region_lmem.c intel_region_ttm.c \
		intel_renderstate.c intel_reset.c intel_ring.c \
		intel_ring_submission.c intel_rps.c intel_runtime_pm.c \
		intel_sa_media.c intel_sbi.c intel_sdvo.c intel_snps_phy.c \
		intel_sprite.c intel_sprite_uapi.c intel_sseu.c \
		intel_step.c intel_tc.c intel_timeline.c intel_tlb.c \
		intel_tv.c intel_uc.c intel_uc_fw.c intel_uncore.c \
		intel_vblank.c intel_vdsc.c intel_vga.c intel_vrr.c \
		intel_wakeref.c intel_wm.c intel_wopcm.c \
		intel_workarounds.c shmem_utils.c skl_scaler.c \
		skl_universal_plane.c skl_watermark.c sysfs_engines.c \
		vlv_dsi.c vlv_dsi_pll.c vlv_sideband.c vlv_suspend.c

# The parts of MINIX-CS.
SRCS+=	i915_minix.c i915_aperture.c
INCS=	include/i915kpi.h
INCSDIR= /usr/include/fbsdkpi/drm-kmod
INCSNAME_include_i915kpi.h= i915kpi.h

# The flags of libdrmkpi, with the i915 options (include/i915kpi_config.h)
# and the include directories of i915.
FBSDKPI_INCDIR=	${DESTDIR}/usr/include/fbsdkpi
LIBDRMKPI=	${NETBSDSRCDIR}/minix/lib/libdrmkpi
CPPFLAGS+=	-nostdinc -ffreestanding -D__FreeBSD__=15 -D_KERNEL \
		-DKLD_MODULE -DINVARIANT_SUPPORT \
		-include ${FBSDKPI_INCDIR}/fbsdkpi_rename.h \
		-I${LIBDRMKPI}/include \
		-I${DRMKMOD}/linuxkpi/gplv2/include \
		-I${DRMKMOD}/linuxkpi/bsd/include \
		-I${LKPI}/common/include -I${LKPI}/dummy/include \
		-include ${LKPI}/common/include/linux/kconfig.h \
		-include ${LKPI}/common/include/linux/compiler_types.h \
		-include ${LIBDRMKPI}/include/drmkpi_config.h \
		-include ${.CURDIR}/include/i915kpi_config.h \
		-I${DRMKMOD}/include -I${DRMKMOD}/include/drm \
		-I${DRMKMOD}/include/uapi -I${DRMKMOD}/drivers/gpu \
		-I${I915} -I${I915}/display -I${.CURDIR}/include \
		-I${FBSDKPI_INCDIR} -I${FBSD} \
		'-DKBUILD_MODNAME="i915kms"' '-DLINUXKPI_PARAM_PREFIX=i915_' \
		-DDRM_SYSCTL_PARAM_PREFIX=_i915kms -DI915
# Warnings in the drm-kmod files do not stop the build: these files are
# not changed for MINIX-CS.
COPTS+=		-Wno-error -Wno-format -Wno-gnu-pointer-arith -Wno-pointer-sign \
		-Wno-cast-qual -Wno-missing-prototypes -Wno-pointer-arith

.include <bsd.lib.mk>
