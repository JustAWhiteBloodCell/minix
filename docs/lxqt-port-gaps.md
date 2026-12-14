# LXQt on MINIX: gap survey

This document compares what LXQt needs with what MINIX supplies.
It lists each gap, its effect, and an estimate of the work.

The target is LXQt 1.4.0. This is the last LXQt release that uses Qt 5.
LXQt 2.x needs Qt 6.6 or later, which needs more than Qt 5.15.

## Method

* The MINIX data comes from test programs that ran on a harness node
  (`mxh exec`). The test programs were compiled with the cross compiler of
  the build. We used the source code only to find the cause of a result.
* The LXQt, Qt, GLib and D-Bus data comes from the upstream build files at
  the release tags in the table below.

| Package | Version | Source of the requirements |
|---|---|---|
| LXQt | 1.4.0 | `CMakeLists.txt` of each component, lxqt-build-tools 0.13.0 |
| KDE Frameworks 5 | 5.101 | `CMakeLists.txt` of KWindowSystem, Solid, KIdleTime |
| Qt | 5.15.2 | qtbase `configure.json`, `src/corelib/thread/qthread_unix.cpp` |
| GLib | 2.50.3 | `configure.ac` |
| D-Bus | 1.12.20 | `configure.ac`, `dbus/dbus-sysdeps-unix.c` |

## Summary

There are three large gaps. Each one stops the port by itself.

1. **Threads.** MINIX has no kernel threads. Qt, GLib and D-Bus need them.
2. **Compiler.** LXQt 1.4 and KDE Frameworks 5.101 set C++17. Clang 3.6
   cannot compile C++17.
3. **Memory management.** MINIX has no `mprotect`, no `shm_open`, and no
   writable shared file mappings.

The other gaps are missing libraries. They need porting work, but no
changes to the MINIX servers.

## Results from MINIX

The test programs ran on a node with the `17231890d` build.

| Feature | Result | Note |
|---|---|---|
| `poll` | Works | |
| `socketpair(AF_UNIX)` | Works | |
| `SCM_RIGHTS` (file descriptor passing) | Works | |
| `getpeereid`, `LOCAL_PEEREID` | Works | D-Bus can use `LOCAL_PEEREID`. |
| `dlopen` | Works | |
| `clock_gettime(CLOCK_MONOTONIC)` | Works | |
| 64-bit compare-and-swap | Works | |
| SysV shared memory (`shmget`, `shmat`) | Works | The `ipc` service supplies it. |
| `__thread` in the main thread | Works | Dynamic and static programs. |
| `__thread` in a second thread | **Fails** | The process gets SIGSEGV. |
| Thread preemption | **Fails** | A thread runs only when the running thread yields. |
| Blocking call in a thread | **Fails** | A blocking `read` stops all threads of the process. |
| `mmap` of a file, `MAP_SHARED`, writable | **Fails** | VM returns `ENXIO`. |
| `mmap` anonymous `MAP_SHARED` across `fork` | **Fails** | The child does not share the pages with the parent. |
| `mmap` of a file, `MAP_SHARED`, read-only | Works | |
| `mprotect` | **Missing** | Not in libc. The dynamic linker maps all segments writable. |
| `shm_open`, `shm_unlink` | **Missing** | Not in libc. |
| `sigaltstack` | **Missing** | Not in libc. |
| `pthread.h`, `libpthread` | **Missing** | `libmthread` supplies the `pthread_*` names. Compile with `-D_MTHREADIFY_PTHREADS` and include `<minix/mthread.h>`. |
| C++14 | Works | Clang 3.6, libc++. |
| C++17 (`-std=c++1z`) | **Fails** | `<optional>` and other C++17 headers are not in libc++. |
| `std::thread`, `std::mutex` | **Fails** | libc++ includes `pthread.h`, which does not exist. |

### `libmthread` gaps

`libmthread` is a user-space thread library. It does not use the kernel.
It has these gaps, in addition to the results above:

* `pthread_mutexattr_settype` always returns `EINVAL`. D-Bus needs it to
  make recursive mutexes.
* There is no `pthread_cancel`, `pthread_cond_timedwait`, or
  `pthread_condattr_setclock`. Qt uses `pthread_cancel`. D-Bus needs
  `pthread_cond_timedwait`.
* The thread switch does not change the TLS pointer. Thus `__thread` and
  C++ `thread_local` are not per thread. Qt uses `thread_local` in
  `qthread_unix.cpp` without a condition.

## Requirements of the packages

### Qt 5.15 (qtbase)

| Requirement | Status on MINIX |
|---|---|
| C++11 compiler | Clang 3.6 is sufficient. |
| Threads (`features.thread`), with `thread_local` | Gap: threads. The `xcb` and `dbus` features need threads. |
| `std::atomic` for function pointers | Not tested. |
| 64-bit `std::atomic` | Optional. The CAS test works. |
| `ppoll`, `pollts`, `poll` or `select` | `poll` works. |
| `dlopen` (plugins) | Works. |
| xcb 1.11 or later | xsrc has 1.11. |
| xcb-util, -image, -keysyms, -icccm, -renderutil 0.3.9 or later | Gap: xsrc has image, keysyms and icccm 0.3.6. xcb-util and xcb-renderutil are not there. |
| xcb-xinput 1.12 | Qt can bundle it (`-bundled-xcb-xinput`). |
| xkbcommon and xkbcommon-x11 0.5.0 or later | Gap: not in xsrc, and Qt does not bundle it. |
| fontconfig 2.6, FreeType 2.3.0 | xsrc has fontconfig 2.11.1 and FreeType 2.6.0. |
| HarfBuzz, PCRE2, libpng, zlib, double-conversion | Qt can bundle them. |
| OpenGL | Optional. Use `-no-opengl`. |
| ICU, iconv, GLib | Optional. |
| MIT-SHM | Optional. Qt uses SysV shared memory, which works. |

### LXQt 1.4.0 and KDE Frameworks 5.101

| Requirement | Status on MINIX |
|---|---|
| C++17 (`CMAKE_CXX_STANDARD 17`, required) | Gap: compiler. Clang 5 is the first version with `-std=c++17`. |
| CMake 3.16 or later (KDE Frameworks) | Gap: no CMake for MINIX. A cross build on the host can use the host CMake. |
| Qt 5.15.2 | Gap: not ported. |
| KWindowSystem 5.101 | Gap: not ported. Needs xcb-keysyms and xcb-res. |
| GLib 2.50 or later (libfm-qt) | Gap: not ported. Needs libffi and PCRE (GLib can use its internal PCRE). |
| menu-cache 1.1.0, libfm-extra, libexif | Gap: not ported. |
| libdbusmenu-qt5 | Gap: not ported. |
| D-Bus session bus (`startlxqt` runs `dbus-launch`) | Gap: not ported. Needs expat (present) and the `libmthread` fixes above. |

These components are optional. A minimal session can omit them:

* lxqt-policykit and lxqt-admin. They need polkit.
* lxqt-powermanagement. It needs KDE Solid and KIdleTime.
* The panel plugins `cpuload`, `networkmonitor`, `sysstat`, `sensors`,
  `volume` and `mount`. They need libstatgrab, libsysstat (Linux `/proc`),
  libsensors, PulseAudio or ALSA, and KDE Solid.
* The `RUNNER_MATH` option of lxqt-runner. It needs muparser.
* The `BUILD_BACKLIGHT_LINUX_BACKEND` option of liblxqt. It needs polkit.
* The `WITH_LIBUDEV` option of lxqt-session.

A minimal session has these components: lxqt-build-tools, libqtxdg,
lxqt-menu-data, liblxqt, qtxdg-tools, lxqt-globalkeys, lxqt-session,
lxqt-panel, lxqt-qtplugin (with libfm-qt and libdbusmenu-qt5), and a window
manager such as Openbox. LXQt does not supply a window manager.

### GLib 2.50

GLib needs iconv, zlib, gettext, libffi 3.0, POSIX threads, `poll` and
`__sync_bool_compare_and_swap`. MINIX has zlib, gettext (`libintl`) and the
atomic operations. MINIX does not have libffi. MINIX libc has `iconv`.

GIO does not know MINIX for socket credentials. GIO checks `__NetBSD__`,
and MINIX does not define `__NetBSD__`. GIO then builds without
credentials. This is not an error.

### D-Bus 1.12

D-Bus needs expat, `pthread_cond_timedwait`, `pthread_mutexattr_init` and
`pthread_mutexattr_settype`. MINIX has expat. The thread functions are the
`libmthread` gaps above. D-Bus finds `LOCAL_PEEREID` for credentials.

## Work items

The work items are in order of dependency. Each estimate is approximate.

| No. | Item | Size | Depends on |
|---|---|---|---|
| 1 | Kernel threads: kernel and PM support for more than one thread in a process, with a per-thread TLS pointer (`%gs`). | Very large | — |
| 2 | `libpthread` on kernel threads, with `pthread.h`. Include the missing functions: cancel, timed wait, mutex types, condition clocks. | Large | 1 |
| 3 | `mprotect` in VM and libc. Then enable the `mprotect` code in the dynamic linker. | Medium | — |
| 4 | Writable `MAP_SHARED` file mappings and shared anonymous mappings across `fork`. Then `shm_open` on a memory file system. | Large | — |
| 5 | `sigaltstack` in PM and libc. | Small | — |
| 6 | Newer LLVM and libc++ (version 11 or later) for MINIX. Build it with the `build.sh` tool chain, then as a native compiler. | Very large | 2 for `std::thread` |
| 7 | CMake for the host cross build. Add a MINIX platform file. | Small | — |
| 8 | Libraries: libffi, libxkbcommon, xcb-util 0.3.9 or later (with xcb-renderutil). | Medium | 6 |
| 9 | Qt 5.15 qtbase, qtsvg, qtx11extras, qttools (`lrelease` only). Use `-no-opengl`. | Large | 2, 6, 8 |
| 10 | GLib 2.50, D-Bus 1.12, menu-cache, libfm, libfm-qt, libdbusmenu-qt5. | Medium | 2, 8 |
| 11 | KWindowSystem 5.101, then the minimal LXQt session and Openbox. | Medium | 9, 10 |

Items 3, 4, 5 and 7 do not depend on threads or the compiler. You can do
them at the same time as item 1.

## How to check a gap again

Compile a test program with the cross compiler of the build:

```sh
R=.mxh/obj.i386
$R/tooldir.*/bin/i586-elf32-minix-clang --sysroot=$R/destdir.i386 \
    -D_MTHREADIFY_PTHREADS -o probe probe.c -lmthread
```

Copy the program to a node and run it:

```sh
harness/bin/mxh push node1 probe /root
harness/bin/mxh exec node1 /root/probe
```

A test program that blocks all threads also blocks the `mxh exec` agent.
Run such a program in the background and stop it with `kill` after a time.
