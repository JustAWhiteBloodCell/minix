# X server update: a current X.Org server, modesetting and Mesa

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
| X server | 1.10.6 (2012) | 26.1.0 (2026-12-16); 21.1.26 in the old series |
| Mesa | 10.3.5 (2014) | 26.x |
| libdrm | 2.4.62 (2015) | 2.4.134 |
| pixman | 0.32 | 0.46.4 |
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
| X server | 26.1.0 (fallback: 21.1.26) | Xorg with `modesetting`, DRI3, Present, glamor |
| libdrm | 2.4.134 (done) | KMS, GEM, `libdrm_intel` |
| Mesa | latest 26.x | `iris` (Intel gen8 and later; the T480 is gen9), `softpipe`, EGL, GBM, GLX |
| pixman | latest | software drawing |
| New dependencies | latest | `xorgproto`, `xtrans`, `libXfont2`, `libxcvt`, `libepoxy`, `libxshmfence`, `libpciaccess`, `libXau`, `libxcb`, `libX11` and the other client libraries as Mesa and the server need them |
| Input | `xf86-input-evdev` 2.11.0, libevdev 1.13.7, mtdev 1.1.7 | the input server gives evdev devices (`/dev/input/eventN`), as FreeBSD does |

The `iris` driver replaces the `i965` driver: Mesa 22 and later do not
have `i965`. `iris` supports Broadwell (gen8) and later.

X.Org 26.1 is the first feature release after 21.1. It builds only with
meson, needs libpciaccess 0.19 or later, and has the `modesetting`
driver. The ports use the build system of the packages (below), thus
26.1 is the target. If 26.1 has a problem that 21.1 does not have, the
port uses 21.1.26.

## Build method

The new components use meson (Mesa, the X server, libdrm, pixman,
libepoxy) or autoconf. The reachover makefiles of NetBSD for X.Org 21.1
pin Mesa at 21.3 and need a large merge of the NetBSD makefile tree.
Thus the plan uses the build systems of the packages:

* `mxh build ports` (`harness/mxh/ports.py`, see "Ports" in
  `harness/README.md`) builds the ports of `minix/ports` in order of
  dependency. Each port has a recipe (`port.toml`: version, SHA-256,
  build system, options) and its patches.
* The harness writes the meson cross file. It uses the cross tools of an
  amd64 build and a copy of its destdir as the sysroot.
* The ports build in their own container (`harness/build/ports`, Ubuntu
  24.04), because meson and Mesa need Python 3.9 or later with `mako`
  and `PyYAML`, and the main container (Ubuntu 18.04) has Python 3.6.
  The cross tools of the main container run in it.
* The result goes to the nodes (the `xorg` suite). Later it goes into
  the X sets of the images, and the same recipes make `pkg` packages
  (`packaging.md`).
* Upstream software stays unmodified where possible. MINIX-CS supplies
  the interfaces that the packages already use on other systems (a
  capability in the system, not a patch in the package). A patch that
  cannot be avoided is in the `patches` directory of the port, is as small
  as possible, and is in the list below.

The old `xsrc` build stays until the new stack replaces it on the T480.

## MINIX-specific work

These items need work in MINIX-CS or in the packages:

1. **OS layer of the X server.** The meson build of the X server 26.1
   gives the system `minix` the `stub` OS layer: no console, no virtual
   terminals, no I/O ports, no PCI. The `modesetting` driver needs none
   of these, because the DRM device sets the mode. The X server opens
   the device that `Option "kmsdev"` gives (for example
   `/dev/dri/card0`). The console of MINIX-CS stays on the frame buffer
   while X runs. Virtual terminal switches are a later item.
2. **libpciaccess.** The X server builds with `-Dpciaccess=false`. Then
   it does not need libpciaccess, and `modesetting` gets the device
   from `kmsdev`. The X server finds no device by itself, because it
   has no udev and no PCI bus scan. A later item: device discovery
   through libdrm (`drmGetDevices2()`) for the platform bus.
3. **libdrm device discovery.** Mesa and the X server find the PCI
   address and the PCI IDs of a DRM device with `drmGetDevice2()`. Linux
   uses sysfs, FreeBSD uses `sysctl`, and OpenBSD and DragonFly use the
   ioctl `DRM_IOCTL_GET_PCIINFO` of the DRM device, which works also on a
   render node. The DRM core of MINIX-CS (`libdrmkpi`) supplies this
   ioctl (`drm_minix.c`, through the ioctl hook of the shim,
   `fbsdkpi_cdev_ioctl_hook()`). Then libdrm needs only to know
   MINIX-CS: the DRM major (140) and the OpenBSD method. Done.
4. **DRI3.** The X server and Mesa share buffers as dma-buf descriptors
   over `SCM_RIGHTS` (works). The i915 shim supplies PRIME. They share
   fences through `libxshmfence`, which needs a mutex and a condition
   variable in shared memory (`pthread_mutexattr_setpshared()` and
   `pthread_condattr_setpshared()` with `PTHREAD_PROCESS_SHARED`), or a
   futex. libpthread supplies process-shared mutexes and condition
   variables: they wait with the `WAITADDR` and `WAKEADDR` calls of the
   kernel on a 32-bit word in shared memory. Done.
5. **i915 ioctls of iris.** `iris` uses `I915_GEM_CREATE_EXT`,
   `I915_GEM_MMAP_OFFSET`, contexts with VM, sync objects and
   `I915_QUERY`. The shim runs the drm-kmod code for them, but no
   program used them on MINIX-CS. Each gap gets a regression test.
6. **Input: evdev.** The upstream releases of `xf86-input-keyboard` and
   `xf86-input-mouse` have no MINIX code: the MINIX code of the old
   drivers is a local change (`harness/build/xsrc-patches`). Thus the
   system gives the interface that the current input stack expects: evdev
   devices, as FreeBSD does (`sys/dev/evdev`). `xf86-input-evdev`,
   libinput (Wayland, later) and the tools of libevdev use them.
   * The input server serves `/dev/input/event0` to `event11`
     (`minix/servers/input/evdev.c`): one evdev device for each keyboard
     (`event0` to `event3`), mouse (`event4` to `event7`) and tablet
     (`event8` to `event11`) slot. A read gives
     `struct input_event` of `<dev/evdev/input.h>`. The ioctls are
     `EVIOCGVERSION`, `EVIOCGID`, `EVIOCGNAME`, `EVIOCGPHYS`,
     `EVIOCGUNIQ`, `EVIOCGPROP`, `EVIOCGBIT`, `EVIOCGKEY`, `EVIOCGLED`,
     `EVIOCGSW`, `EVIOCGABS`, `EVIOCGRAB`, `EVIOCGREP`, `EVIOCSCLOCKID`
     and the `EV_LED` writes.
   * The input server converts the HID usages of the drivers to evdev
     codes, with the table of FreeBSD `evdev_utils.c`.
   * A keyboard has `EV_KEY`, `EV_LED` and `EV_REP`. A mouse has `EV_REL`
     (X, Y, wheels) and the buttons. A tablet has `EV_ABS` X and Y
     (0 to `INPUT_ABS_MAX`), the wheels and the buttons. A driver gives the
     events of a tablet with its own device kind, because
     `xf86-input-evdev` ignores the absolute axes of a device that also
     has relative axes.
   * A driver marks the events of one report with `INPUT_FLAG_MORE`,
     except the last one. The input server sends `SYN_REPORT` after the
     last one. A driver without the flag gives one report per event.
   * While a process holds `EVIOCGRAB`, the events of the device do not
     go to TTY and the multiplexers.
   * `<linux/input.h>` includes `<dev/evdev/input.h>`, as the
     `evdev-proto` port of FreeBSD does, so that mtdev and
     `xf86-input-evdev` build without change.
   * `EVIOCGRAB` is an `_IOWINT` ioctl: its argument is an int value, not
     a pointer. libc gives the driver such an ioctl as `_IOW` with the
     value in memory (`<sys/ioccom.h>`).
   * POSIX puts the realtime functions in `-lrt`. MINIX-CS has them in
     libc; an empty `librt` lets programs link with `-lrt` (libevdev).
   * A PS/2 mouse counts Y up. pckbd gives Y down, as HID and evdev do
     (the old `xf86-input-mouse` changes the sign back).
   * libudev: the port `libudev-devd` (the libudev of FreeBSD, with no
     udev daemon) finds the evdev devices and the DRM devices in `/dev`
     and gets their properties with ioctls. The X server (`-Dudev=true`)
     adds the input devices with it. Without a configuration, the
     `modesetting` driver opens the first DRM device with dumb buffers.
     Thus the X server starts without `xorg.conf`. The platform bus of
     the X server (`-Dudev_kms=true`, for more than one GPU) needs
     libpciaccess: a later item.
     The input server gives `ENXIO` for the evdev device of a slot
     without a driver: the devfs nodes of all slots are always there,
     and libudev finds only the slots that have a device. The base
     system has the FreeBSD names that the port needs: `<net/ethernet.h>`,
     `LLINDEX()` of `<net/if_dl.h>`, and `ioctl()` in `<sys/ioccom.h>`.
   * Regression checks: `harness/guest/regress/evdev.c` (the ioctls);
     the `smoke` suite reads the PS/2 keyboard and mouse
     (`harness/guest/input/evdevread.c`); the `usb` suite reads the USB
     tablet; the `xorg` suite reads key, button and motion events in X
     (`harness/guest/xorg/xinputread.c`). Done.
7. **A DRM device in QEMU.** `modesetting` needs a KMS device. The
   i915 service needs an Intel GPU. The service `bochs`
   (`minix/drivers/video/bochs`, driver `minix/lib/libbochskpi`) is a KMS
   driver for the Bochs display of QEMU on `libdrmkpi`, with dumb
   buffers and damage clips. The harness checks the screen with
   `screendump`. Mesa `softpipe` gives GL on it. Done.
8. **SA_SIGINFO.** The X server catches `SIGBUS` with `SA_SIGINFO` and
   uses `si_addr` to find the shared memory of a client that became
   invalid (`os/busfault.c`). MINIX-CS did not have `SA_SIGINFO`. The
   kernel puts a `siginfo_t` in the signal frame. PM records the sender
   of `kill()`. VM and the CPU exceptions of the kernel give the fault
   address. A page of a file mapping that VM cannot get (for example
   after the end of the file) gives `SIGBUS`, as POSIX specifies.
   Regression check: `harness/guest/regress/siginfo.c`.
9. **Seals of memfd files.** The X server seals its memfd files with
   `F_SEAL_SHRINK` (`fcntl(2)`, `F_ADD_SEALS`). VFS keeps the seals of
   a memfd file in its vnode, and checks `F_SEAL_SHRINK` and
   `F_SEAL_GROW` at `ftruncate()` and at a write. The seals that limit
   writes (`F_SEAL_WRITE`, `F_SEAL_FUTURE_WRITE`) need a check of the
   writable shared mappings in VM: they give `EINVAL` (a later item).
   Regression check: `harness/guest/regress/memfd_seals.c`.
10. **reallocarray().** The X server uses `reallocarray()` of
   POSIX.1-2024. `<stdlib.h>` declares it in the default name space,
   and it gives `ENOMEM` on an overflow. Regression check:
   `harness/guest/regress/reallocarray.c`. Done.

## Local patches

Each patch that a port needs, with the reason. The goal is an empty list.

| Port | Patch | Reason |
|---|---|---|
| libdrm | `0001-minix-device-info.patch` | libdrm must know the DRM major of MINIX-CS (140) and use the OpenBSD method (`DRM_IOCTL_GET_PCIINFO`) for the PCI information. 4 `#if` lines and 3 lines for the major. |
| libdrm | `0002-minor-of-other-node-type.patch` | On the systems other than Linux and FreeBSD, `drmGetRenderDeviceNameFromFd()` and the other name functions use the minor number of the open node for the name of the other node type: `card0` gives `renderD0`, not `renderD128`. The X server opens that name for each DRI3 client. The patch changes the minor to the base minor of the other type. 7 lines; a candidate for upstream (OpenBSD has the same problem). |
| xorgproto | `0001-minix-csrg-based.patch` | `<X11/Xosdefs.h>` defines `CSRG_BASED` (a BSD system) for MINIX-CS, as for NetBSD. The X server then includes `<termios.h>` and uses the BSD functions. 1 line. |
| xorg-server | `0001-fb-slot-without-pciaccess.patch` | A server without libpciaccess stops with "Cannot run in framebuffer mode" when a driver claims a frame buffer slot, also when no PCI slot is claimed. The patch makes the check false without libpciaccess, as no PCI slot can be claimed. 1 line; a candidate for upstream. |
| libevdev | `0001-minix-freebsd-evdev.patch` | libevdev selects its copy of the Linux evdev header by system. The patch gives MINIX-CS the FreeBSD header, as the interface is the one of FreeBSD. 3 lines; a candidate for upstream. |
| libudev-devd | `0001-minix-evdev.patch` | libudev-devd asks the sysctl `kern.features.evdev_support` of FreeBSD if the kernel has evdev; the input server of MINIX-CS always has it. 4 lines. |
| Mesa | `0001-minix-os.patch` | Mesa knows each system by name: the patch adds MINIX-CS to the systems with KMS and DRM (`meson.build`), to the BSD systems of `util/detect_os.h`, and to the systems without the `pthread_setaffinity_np()` of Linux (MINIX-CS has the one of NetBSD, as NetBSD). 9 lines; a candidate for upstream. |

The ports container (`harness/build/ports`) has one patch of a build tool:
`libtool-minix.patch` makes `libtool.m4` treat MINIX-CS as NetBSD with ELF,
so that the autotools ports build shared libraries. `mxh build ports` runs
`autoreconf` for each autotools port. This patch is also a candidate for
upstream libtool.

The old tree has these patches (`harness/build/xsrc-patches`). The new
stack must not need them:

| Patch | Use in the old tree |
|---|---|
| `0001-pthread` | libpthread for the X server. |
| `0002-minix-mouse-absolute` | Absolute mouse positions (the tablet of QEMU) in `xf86-input-mouse`, and Y down as in HID. |
| `0003-intel-sna-clear-ioctl-arguments` | A fix of SNA in `xf86-video-intel`: clear the ioctl arguments. The new stack does not use that driver. |
| `0004-devfs-input-names` | The names of the input devices of devfs. |

## Stages

| No. | Stage | Test | Estimate |
|---|---|---|---|
| 0 | Build container with meson, the meson cross file, `mxh build ports` with the first package (libdrm) | `drmdevice` of libdrm on a node (`xorg` suite) | Done |
| 1 | Bochs KMS driver for QEMU | `modetest` sets a mode and draws; `screendump` shows it (`xorg` suite) | Done |
| 2 | pixman, the protocol headers, the client libraries, the X server 26.1 with `modesetting` (no glamor), the input drivers | Xorg starts on the Bochs device and on i915, and answers `xdpyinfo`; `screendump`; the input smoke check | 4 to 6 days; done: the X server on the Bochs device and the input (evdev) (`xorg` suite), and the X server on i915 of the T480 (eDP and HDMI at 1920x1080). The X server uses `xkbcomp` 1.5.0 and xkeyboard-config 2.48 of the ports: the `xkbcomp` of the base system does not know some key symbols of the server |
| 3 | Mesa with `softpipe`, GLX, EGL and GBM | `glxinfo` and `glxgears` on a node | Done on QEMU: Mesa 26.3.3 with `softpipe` renders through GLX of the X server (`glxinfo`, `glxgears` at approximately 200 frames per second) and through EGL on GBM without X (`harness/guest/xorg/eglgbm.c`). `eglinfo -p gbm` (the EGL default display) needs a DRM render node: it works on i915 of the T480, and not on the Bochs display, which has no render node (as on Linux). The gaps that Mesa found in MINIX-CS, each with a regression check: `pthread_mutex_timedlock()`, the `pshared` attributes, the CPU time clocks (`CLOCK_THREAD_CPUTIME_ID`, `pthread_getcpuclockid()`), `<stdalign.h>`, `<stdnoreturn.h>`, `static_assert`, `sincos()` |
| 4 | Mesa `iris`, glamor and DRI3 on the T480 | `glxinfo` shows `iris`; `glxgears`; Xorg with glamor | Done: Mesa builds `iris` (with the native `mesa_clc` of the ports container). On the T480, glamor runs on `iris` (OpenGL 4.6 on the UHD 620), and the DRI3 GL clients use `iris` with direct rendering (`glxgears` at the refresh rate of the panel, approximately 180 frames per second without vertical sync). The gaps that this stage found, each with a regression check: the `atexit()` handlers of an object that `dlclose()` unloads, `alloca()` with `-std=c11`, the libraries of the ports that linked with the libraries of the base system, and the render node name of libdrm |
| 5 | The new stack becomes the default; LXQt work continues on it | all suites with `--x11` | Done: the images from packages (`--from-packages`) with an X11 set have the packages of all ports, and their files replace the files of the base X packages. The X server needs no configuration: `modesetting` finds the DRM device and uses glamor, and libudev gives the input devices. `/etc/rc` starts the Bochs DRM driver when the PCI bus has the Bochs display of QEMU. The `install-packages` suite starts X on the installed system |

The total is approximately 3 to 4 weeks of work. The estimate has a large
error: stages 2 and 4 can find gaps in MINIX-CS. Long builds of Mesa
(approximately 20 minutes) and of the system (30 to 60 minutes) add
time.

## Tests

* A regression check for each gap that the work finds (AGENTS.md).
* The `xorg` suite: the `bochs` service, libdrm (`drmdevice`) and a
  mode set with `modetest`, which the harness reads from the screen.
  Next: the X server starts with `modesetting` on the Bochs device, a
  client connects, `screendump` shows the root window, and `glxinfo`
  shows the GL renderer.
* The `fbsdkpi` suite checks `DRM_IOCTL_GET_PCIINFO` with the DRM test
  driver.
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
