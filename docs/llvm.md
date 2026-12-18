# LLVM 13 and libc++ 13

This document gives the design of the compiler upgrade of MINIX-CS: Clang,
LLVM and libc++ 13 instead of version 3.6. It is item 6 of
`lxqt-port-gaps.md`.

## Goals

* C++17 for programs. LXQt 1.4 and KDE Frameworks 5.101 set C++17, and Qt
  5.15 needs C++11 with many C++14 features. Clang 3.6 and libc++ 3.8
  cannot compile them.
* One compiler for the cross build (`build.sh` tools) and for the native
  compiler in the image.
* A build with BSD make, as the rest of the system, without CMake.

## Decisions

### L1. The LLVM tree of NetBSD 10

NetBSD 10 has LLVM and Clang 13.0.0 in `external/apache2/llvm`: the
sources (`dist/llvm`, `dist/clang`, `dist/libcxx`) and BSD makefiles
(reachover makefiles) that build them. MINIX-CS imports this tree. The
MINIX-CS userland and its makefiles come from NetBSD, thus the NetBSD
makefiles need few changes. `external/bsd/libc++` of NetBSD 10 builds
libc++ 13 with `libcxxrt`, as the libc++ 3.8 build of MINIX-CS.

The import replaces `external/bsd/llvm` (LLVM 3.6) when the new compiler
builds the whole system.

Version 13 is the version of a NetBSD release, thus its makefiles and its
NetBSD changes are tested. Later versions need their makefiles from
NetBSD-current and are a later step.

### L2. The target triple x86_64-elf64-minix

LLVM 13 has the operating system `minix` in `llvm::Triple` and a small
Minix tool chain in the Clang driver. MINIX-CS keeps the triple of its
cross tools (`MACHINE_GNU_PLATFORM`, `x86_64-elf64-minix`). The Minix
tool chain gets the MINIX-CS rules of Clang 3.6:

* The libraries in `=/usr/lib`, libc++ as the C++ library, and its headers
  in `=/usr/include/c++`.
* The assembler with `--64` and the linker with `-m elf_x86_64_minix`
  (`-m elf_i386_minix` and `--32` on i386).
* The start files and the libraries of the NetBSD tool chain of Clang.
* The macros `__minix` and `__minix__` (`MinixTargetInfo`) for x86 and
  x86_64.

### L3. The changes of MINIX 3 for Clang 3.6 are not necessary

Clang 3.6 of MINIX 3 has changes for a system without `mprotect`, without
threads and without `st_blksize`. MINIX-CS has these (items 1 to 3 of
`lxqt-port-gaps.md`), thus the port does not apply them.

### L4. The linker and the assembler of binutils 2.23

MINIX-CS keeps GNU `ld` 2.23 (with the emulation `elf_x86_64_minix`).
Clang 13 assembles with its integrated assembler. This assembler can
write relocations that `ld` 2.23 does not know (`R_X86_64_REX_GOTPCRELX`
and `R_X86_64_GOTPCRELX`). The LLVM configuration of NetBSD 10 sets
`ENABLE_X86_RELAX_RELOCATIONS` to 0, thus the integrated assembler does not
write these relocations. A newer linker is a later step.

### L5. The host compiler

The tools stage compiles LLVM 13 with the compiler of the build container
(GCC 7 of Ubuntu 18.04). LLVM 13 needs GCC 5.1 or later.

### L6. MINIX takes the NetBSD code of libc++ and of LLVM Support

libc++ and the `Support` library of LLVM select the host code with
`__NetBSD__` (locales, threads, `statvfs`, signals, memory protection).
MINIX-CS has the NetBSD interfaces for this code. Thus the conditions
are `(defined(__NetBSD__) || defined(__minix))`.

### L7. The warnings of Clang 13

Clang 13 has more warnings than Clang 3.6, and it puts a global variable
without an initializer in `.bss` (`-fno-common`). `share/mk/bsd.sys.mk`
gives:

* `-fcommon`, because many programs and services define the same
  variable in more than one file. Each such definition is a work item.
* `-Wno-error=` for the new warnings in the list `CLANG13_NOERROR`. The
  warnings stay on, thus the build log shows them. Each warning in the
  list is a work item. The build fixes the warnings that show a bug.

### L8. Constructors in `.init_array`

Clang 13 puts constructors and destructors in `.init_array` and
`.fini_array`, not in `.ctors` and `.dtors`. The C run-time (`crt0`)
calls the functions of both kinds for the program. The dynamic linker
calls them for the shared libraries (`HAVE_INITFINI_ARRAY`). Thus
objects of both compilers work together.

## Stages

1. Import `external/apache2/llvm` and `external/bsd/libc++` of NetBSD 10
   without changes, next to `external/bsd/llvm`.
2. The Minix target in `dist` (L2, L4). The tools stage builds the cross
   compiler `x86_64-elf64-minix-clang` 13. The system (amd64, SMP)
   compiles with it: fix the new errors and warnings in the sources.
   Test: the `smoke`, `regress`, `threads` and `posix` suites pass.
3. libc++ 13 and `libcxxrt`. Test: a C++17 program (with
   `std::optional`, `std::variant`, `std::string_view`, structured
   bindings and `if constexpr`) and the `cmake` suite.
4. The native compiler: `clang` 13 in the image (`MKLLVM`). Test: the
   node compiles the C++17 program.
5. Remove `external/bsd/llvm`.

## Status

Stages 1 to 4 are complete on amd64 (SMP). The tools stage, the system,
libc++ 13 and the native `clang` 13 compile with Clang 13. The `smoke`,
`threads`, `regress`, `posix` and `cmake` suites pass. The `regress`
suite compiles a C++17 program on the node (`cxx17.cpp`).

Stage 5 is complete: `external/bsd/llvm` is removed. The work items of
L7 stay open.

The passes of `minix/llvm` (live update) use the interface of LLVM 3.4.
`generate_gold_plugin.sh` takes the LLVM 13 sources, but the passes do not
compile with LLVM 13. The port of these passes is a work item.
