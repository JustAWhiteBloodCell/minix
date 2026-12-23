# X server update: X.Org 21.1, modesetting and Mesa

This document gives the plan to replace the X stack of MINIX-CS with
current releases. The goal is the generic `modesetting` driver of the X
server on the DRM devices of MINIX-CS, and 3D acceleration on Intel
graphics through Mesa.

## Current state

The X stack comes from the `xsrc` tree of MINIX 3.4.0 (2016), which is
the X tree of NetBSD 6/7. `mxh build --x11` clones it and builds it with
the reachover makefiles in `external/mit/xorg`.

| Component | In the tree | Current release |
|---|---|---|
| X server | 1.10.6 (2012) | 21.1.22 |
| Mesa | 10.3.5 (2014) | 26.x |
| libdrm | 2.4.62 (2015) | 2.4.12x |
| pixman | 0.32 | 0.46 |
| Intel X driver | xf86-video-intel 2.99.917 (SNA) | not maintained upstream |
| Protocol headers | separate `*proto` packages | `xorgproto` |

The kernel side is current: the `i915` service runs the i915 driver of
drm-kmod 6.12-lts (`device-model.md`, item L6.2). Xorg 1.10 with the
intel driver (SNA) runs on it. The 1.10 server has no `modesetting`
driver, no DRI3, no Present extension and no glamor.

No branch has work on a newer X server, Mesa or Wayland. The LXQt work
(`lxqt-port-gaps.md`) added libxkbcommon 0.5.0, xcb-util 0.4 and libffi
to the old tree.

## Target

| Component | Version | Use |
|---|---|---|
| X server | 21.1.x (latest) | Xorg with `modesetting`, DRI3, Present, glamor |
| libdrm | latest 2.4.x | KMS, GEM, `libdrm_intel` |
| Mesa | latest 26.x | `iris` (Intel gen8 and later; the T480 is gen9), `softpipe`, EGL, GBM, GLX |
| pixman | latest | software drawing |
| New dependencies | latest | `xorgproto`, `xtrans`, `libXfont2`, `libxcvt`, `libepoxy`, `libxshmfence`, `libpciaccess`, `libXau`, `libxcb`, `libX11` and the other client libraries as Mesa and the server need them |
| Input drivers | `xf86-input-keyboard`, `xf86-input-mouse` (latest) | MINIX-CS has no evdev; the MINIX changes of the old drivers move to the new releases |

The `iris` driver replaces the `i965` driver: Mesa 22 and later do not
have `i965`. `iris` supports Broadwell (gen8) and later.

## Build method

The new components use meson (Mesa, the X server, libdrm, pixman,
libepoxy) or autoconf. The reachover makefiles of NetBSD for X.Org 21.1
pin Mesa at 21.3 and need a large merge of the NetBSD makefile tree.
Thus the plan uses the build systems of the packages:

* A meson cross file for MINIX-CS (`minix/meson/minix-amd64.ini`), next
  to the CMake toolchain file (`minix/cmake`). It uses the cross tools
  and the sysroot of the object directory of an amd64 build.
* A new build container, because meson and Mesa need Python 3.9 or later
  with `mako` and `PyYAML`, and the current container (Ubuntu 18.04) has
  Python 3.6. The cross tools of the object directory run in the new
  container.
* A recipe for each package (version, SHA-256, configure options), and
  `mxh build xorg`, which builds the packages in order of dependency into
  a staging directory, then makes the `xbase`, `xcomp` and `xserver`
  sets from it. Later the same recipes make `pkg` packages
  (`packaging.md`).
* The MINIX changes of each package are patches in the recipe, and go
  upstream where possible. A change goes into the system (a capability)
  and not into the package where this is possible.

The old `xsrc` build stays until the new stack replaces it on the T480.

## MINIX-specific work

These items need work in MINIX-CS or in the packages:

1. **OS layer of the X server.** The `bsd` code of
   `hw/xfree86/os-support` has MINIX changes in 1.10 (`__minix`):
   I/O access through `/dev/mem`, the console, and PCI. These move to
   21.1. The `modesetting` driver needs little of this layer, because
   the DRM device sets the mode.
2. **libpciaccess.** The MINIX back end (`minix_pci.c`) moves to the
   current release.
3. **libdrm device discovery.** Mesa and the X server find the PCI
   address of a DRM device with `drmGetDevice2()`. Linux uses sysfs and
   FreeBSD uses `sysctl`. MINIX-CS needs a method; the first choice is the
   bus ID of the DRM device (`DRM_IOCTL_GET_UNIQUE`, which drm-kmod
   supplies) and `/proc/pci`.
4. **DRI3.** The X server and Mesa share buffers as dma-buf descriptors
   over `SCM_RIGHTS` (works), and share fences through `libxshmfence`
   on `memfd_create` (works). The i915 shim supplies PRIME.
5. **i915 ioctls of iris.** `iris` uses `I915_GEM_CREATE_EXT`,
   `I915_GEM_MMAP_OFFSET`, contexts with VM, sync objects and
   `I915_QUERY`. The shim runs the drm-kmod code for them, but no
   program used them on MINIX-CS. Each gap gets a regression test.
6. **Input.** The keyboard and mouse drivers of 21.1 need the MINIX
   changes of the old drivers (`harness/build/xsrc-patches`).
7. **A DRM device in QEMU.** `modesetting` needs a KMS device. The
   harness nodes have none: the i915 service needs an Intel GPU. A small
   KMS driver for the Bochs display of QEMU (`-vga std`) on `libdrmkpi`
   gives the nodes a KMS device and dumb buffers. The harness then checks
   the screen with `screendump`. Mesa `softpipe` gives GL on it.

## Stages

| No. | Stage | Test | Estimate |
|---|---|---|---|
| 0 | Build container with meson, the meson cross file, `mxh build xorg` with the first package (libdrm) | `drmdevice` of libdrm on a node with the DRM test driver | 1 to 2 days |
| 1 | Bochs KMS driver for QEMU | `modetest` sets a mode and draws; `screendump` shows it | 1 to 2 days |
| 2 | pixman, the protocol headers, the client libraries, the X server 21.1 with `modesetting` (no glamor), the input drivers | Xorg starts on the Bochs device and on i915, and answers `xdpyinfo`; `screendump`; the input smoke check | 4 to 6 days |
| 3 | Mesa with `softpipe`, GLX, EGL and GBM | `glxinfo` and `glxgears` on a node | 2 to 3 days |
| 4 | Mesa `iris`, glamor and DRI3 on the T480 | `glxinfo` shows `iris`; `glxgears`; Xorg with glamor | 3 to 7 days; most of the risk is in the i915 shim |
| 5 | The new stack becomes the default; LXQt work continues on it | all suites with `--x11` | 1 to 2 days |

The total is approximately 3 to 4 weeks of work. The estimate has a large
error: stages 2 and 4 can find gaps in MINIX-CS. Long builds of Mesa
(approximately 20 minutes) and of the system (30 to 60 minutes) add
time.

## Tests

* A regression check for each gap that the work finds (AGENTS.md).
* An `xorg` suite: the X server starts with `modesetting` on the Bochs
  device, a client connects, `screendump` shows the root window, and
  `glxinfo` shows the GL renderer.
* On the T480: the same checks with i915, plus `iris` and glamor. Tests
  on the T480 are made with the T480 work, because that computer is
  shared.

## Risks

* Mesa can need tools that run on the build host (for example
  `mesa_clc` for the precompiled kernels of Intel drivers). These build
  in the container with the LLVM of the host.
* `llvmpipe` needs LLVM in MINIX-CS. MINIX-CS has LLVM 13; Mesa can need
  a newer LLVM. `softpipe` does not need LLVM.
* The i915 shim has not run a Gallium driver. Fences and sync objects
  have tests only with the test driver.
