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

The three large gaps of the survey are closed or small:

1. **Threads.** Kernel threads, `libpthread` and `__thread` work (see
   `kernel-threads.md`).
2. **Compiler.** LXQt 1.4 and KDE Frameworks 5.101 set C++17. Clang 13
   and libc++ 13 compile C++17 (amd64). See `llvm.md`.
3. **Memory management.** MINIX has `mprotect`, `shm_open`,
   `memfd_create`, shared anonymous memory and writable shared mappings of
   disk files (MFS).

The other gaps are missing libraries. They need porting work, but no
changes to the MINIX servers.

## Results from MINIX

The test programs ran on nodes with amd64 builds. The thread rows were
checked again on the `5270fa692` build (amd64 SMP).

| Feature | Result | Note |
|---|---|---|
| `poll` | Works | |
| `kqueue`, `kevent` | Works | `EVFILT_READ`, `EVFILT_WRITE`, `EVFILT_TIMER`, `EVFILT_VNODE`, `EVFILT_PROC` and `EVFILT_SIGNAL`. |
| POSIX AIO (`aio_read`, `aio_suspend`, `lio_listio`) | Works | Worker threads in libc. `SIGEV_THREAD` gives `EINVAL`. |
| `socketpair(AF_UNIX)` | Works | |
| `SCM_RIGHTS` (file descriptor passing) | Works | |
| `getpeereid`, `LOCAL_PEEREID` | Works | D-Bus can use `LOCAL_PEEREID`. |
| `dlopen` | Works | |
| `clock_gettime(CLOCK_MONOTONIC)` | Works | |
| 64-bit compare-and-swap | Works | |
| SysV shared memory (`shmget`, `shmat`) | Works | The `ipc` service supplies it. |
| SysV message queues (`msgget`, `msgsnd`) | Works | The `ipc` service supplies them. |
| POSIX message queues (`mq_open`, `mq_send`) | Works | The `mqueue` driver supplies them (`/dev/mqueue`). |
| `__thread` | Works | Each kernel thread has its own TLS block. |
| Thread preemption | Works | The threads are kernel threads; the kernel preempts them. |
| Blocking call in a thread | Works | A blocking `read` stops only its thread. |
| `mmap` of a file, `MAP_SHARED`, writable | Works | SHMFS (`/dev/shm`, `shm_open`, `memfd_create`): each file is a memory object of VM. MFS: the mapping maps the block cache, and `msync`, `munmap` and the exit of the process write the changes back. Other file systems give `ENODEV`. |
| `mmap` anonymous `MAP_SHARED` across `fork` | Works | The mapping is a memory object of VM. |
| `mmap` of a file, `MAP_SHARED`, read-only | Works | |
| `mprotect` | Works | VM keeps the protection of each region. On i386, `PROT_WRITE` gives read access too, and `PROT_READ` gives execute access. The dynamic linker protects the text segments. |
| `shm_open`, `shm_unlink`, `memfd_create` | Works | Files of SHMFS on `/dev/shm`. File seals (`F_ADD_SEALS`) are not available. |
| `sigaltstack` | Works | PM keeps the stack of each thread; the kernel puts the signal frame on it for `SA_ONSTACK` handlers. |
| `pthread.h`, `libpthread` | Works | NetBSD libpthread on kernel threads. Link with `-lpthread`. |
| C++14 | Works | Clang 13, libc++ 13 (amd64). |
| C++17 (`-std=c++17`) | Works | Clang 13, libc++ 13 (amd64). The `regress` suite compiles a C++17 program. |
| `std::thread`, `std::mutex` | Works | Compile with `-std=c++11 -pthread` or later. |

## Requirements of the packages

### Qt 5.15 (qtbase)

| Requirement | Status on MINIX |
|---|---|
| C++11 compiler | Clang 13 (amd64). |
| Threads (`features.thread`), with `thread_local` | Works: kernel threads, `libpthread` and `__thread`. |
| `std::atomic` for function pointers | Not tested. |
| 64-bit `std::atomic` | Optional. The CAS test works. |
| `ppoll`, `pollts`, `poll` or `select` | `poll`, `select`, `pollts` and `pselect` work. `poll` uses `select` in libc. |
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
| C++17 (`CMAKE_CXX_STANDARD 17`, required) | Clang 13 (amd64). |
| CMake 3.16 or later (KDE Frameworks) | Cross builds: CMake 3.27 in the build container, with `minix/cmake/minix-amd64.cmake`. No native CMake. |
| Qt 5.15.2 | Gap: not ported. |
| KWindowSystem 5.101 | Gap: not ported. Needs xcb-keysyms and xcb-res. |
| GLib 2.50 or later (libfm-qt) | Gap: not ported. Needs libffi and PCRE (GLib can use its internal PCRE). |
| menu-cache 1.1.0, libfm-extra, libexif | Gap: not ported. |
| libdbusmenu-qt5 | Gap: not ported. |
| D-Bus session bus (`startlxqt` runs `dbus-launch`) | Gap: not ported. Needs expat (present). |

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
`pthread_mutexattr_settype`. MINIX has expat and libpthread. D-Bus finds
`LOCAL_PEEREID` for credentials.

## Work items

The work items are in order of dependency. Each estimate is approximate.

| No. | Item | Size | Depends on |
|---|---|---|---|
| 1 | Kernel threads: more than one thread in a process, with a per-thread TLS base (`%gs`). See `kernel-threads.md`. **Done.** | Very large | — |
| 2 | `libpthread` on kernel threads, with `pthread.h`. Include the missing functions: cancel, timed wait, mutex types, condition clocks. **Done.** | Large | 1 |
| 3 | `mprotect` in VM and libc. Then enable the `mprotect` code in the dynamic linker. **Done.** | Medium | — |
| 4 | Writable `MAP_SHARED` file mappings and shared anonymous mappings across `fork`. Then `shm_open` on a memory file system. **Done**: shared anonymous memory, SHMFS (memory objects of VM), and writable shared mappings of MFS files. | Large | — |
| 5 | `sigaltstack` in PM and libc. **Done.** | Small | — |
| 6 | Newer LLVM and libc++ (version 11 or later) for MINIX. Build it with the `build.sh` tool chain, then as a native compiler. **Done** on amd64: LLVM 13 (`llvm.md`). | Very large | 2 for `std::thread` |
| 7 | CMake for the host cross build. Add a MINIX platform file. **Done** (`minix/cmake`, the `cmake` suite). | Small | — |
| 8 | Libraries: libffi, libxkbcommon, xcb-util 0.3.9 or later (with xcb-renderutil). **Done**: libffi 3.4.6, xcb-util 0.4, libxkbcommon 0.5.0. | Medium | 6 |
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
    -o probe probe.c -lpthread
```

Copy the program to a node and run it:

```sh
harness/bin/mxh push node1 probe /root
harness/bin/mxh exec node1 /root/probe
```

A test program that blocks all threads also blocks the `mxh exec` agent.
Run such a program in the background and stop it with `kill` after a time.
