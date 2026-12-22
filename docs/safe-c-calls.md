# Safe C library calls

This document gives the design to replace C library calls that can write or
read past the end of a buffer, where a safe call is better. The level to
reach is OpenBSD. The stages at the end of the document give the status.

## Summary

1. The code of MINIX-CS itself has 275 calls of `strcpy`, `strcat` and
   `sprintf`. 71 of them are in the kernel, the servers, the file systems,
   the drivers and the libraries. All of them get a safe call.
2. After a directory is clean, the compiler refuses these calls in it.
3. Imported code (NetBSD, FreeBSD, LLVM and others) is not edited. It gets
   protection from the compiler and from libc: the stack protector and
   `_FORTIFY_SOURCE`. Both are off for the full system.
4. `strlen` stays. It is safe on a string that ends with a NUL. The rule is
   for the data that comes from outside: find the end of the string first.
5. A new name for a call does not repair a wrong size or a missing NUL. The
   review found five defects, and none of them comes from `strcpy`, `strcat`
   or `sprintf`. Thus the review of each site is the work, not the
   replacement of the name.

## What OpenBSD does

The facts in this section come from the current sources and manual pages of
OpenBSD (see "Sources").

| Method | OpenBSD | MINIX-CS |
|---|---|---|
| `strlcpy`, `strlcat`, `strtonum`, `reallocarray` | Yes, in libc | Yes, in libc |
| `recallocarray`, `freezero`, `explicit_bzero` | Yes, in libc | No. `explicit_memset` does the work of `explicit_bzero` |
| Link warning for `strcpy`, `strcat`, `stpcpy`, `wcscpy`, `sprintf`, `vsprintf`, `rand`, `random` | Yes (`APIWARN`, which `lib/libc/Makefile.inc` sets) | No |
| Link warning for `tmpnam`, `tempnam` | Yes | Yes, also for `gets`, `mktemp` and `getwd` |
| `strcpy`, `strcat` and `sprintf` in the kernel | Not declared in `libkern.h` and `systm.h`. The kernel has `strlcpy`, `strlcat` and `snprintf` | The kernel library (`libminc`) has them |
| Allocation of an array in the kernel | `mallocarray(9)` | Only in `libfbsdkpi`, for drivers |
| `%n` in `printf` | Writes to syslog and stops the program | Stores the count |
| Stack protector | On by default, "strong" mode | Off |

OpenBSD has no link warning for `strlen`, `strncpy`, `memcpy` and `atoi`.
Its manual pages tell that `strncpy` does not always put a NUL at the end,
and that `strtonum` is safer than `atoi`.

## What the tree has

The counts are calls in C and C++ files at commit `55c305b11`, without
comments and strings. The search does not know which `#if` is active, thus
the counts are approximate.

"Banned" is `gets`, `strcpy`, `strcat`, `stpcpy`, `sprintf` and `vsprintf`.
"Review" is `strncpy`, `strncat`, `strtok`, `atoi` and its family, `scanf`
and its family, `mktemp`, `tmpnam`, `tempnam`, `alloca`, `rand`, `random`
and their seed calls, `system`, `popen` and `getwd`.

| Origin | Files | Banned | Review | `strlen` |
|---|---|---|---|---|
| MINIX-CS code in `minix/` | 1741 | 275 | 188 | 413 |
| Guest programs in `harness/guest` | 215 | 35 | 58 | 40 |
| Tests in `minix/tests` | 141 | 158 | 277 | 127 |
| Imported code in `minix/` (lwIP, ACPICA, `diff`, `grep` and others) | 609 | 50 | 38 | 202 |
| NetBSD programs and libraries | 4170 | 452 | 1311 | 1572 |
| `sys` and `common` | 3949 | 99 | 290 | 180 |
| `external` | 13983 | 1656 | 1128 | 3813 |
| `crypto` | 1618 | 25 | 182 | 815 |

The banned calls of the MINIX-CS code are in these areas:

| Area | `strcpy` | `strcat` | `sprintf` |
|---|---|---|---|
| `minix/kernel` | 12 | 5 | 0 |
| `minix/servers` | 11 | 11 | 0 |
| `minix/fs` | 5 | 3 | 0 |
| `minix/drivers` | 6 | 0 | 0 |
| `minix/lib` | 16 | 1 | 1 |
| `minix/commands` | 87 | 41 | 67 |
| `minix/usr.bin`, `minix/usr.sbin` | 5 | 3 | 1 |

Many of these calls are correct: the code compares the lengths before the
copy, or copies a constant. They change also. A reader then does not have
to find the check, and the compiler can refuse the call in the directory.

### The safe calls that each part has

* **Programs** (libc): `strlcpy`, `strlcat`, `strnlen`, `snprintf`,
  `asprintf`, `strtonum`, `strtoi`, `strtou`, `reallocarray`,
  `reallocarr`, `mkstemp`, `arc4random` and its family, `explicit_memset`
  and `consttime_memequal`.
* **Kernel and services** (`libminc`): `strlcpy`, `strlcat`, `strnlen`,
  `snprintf`, `strdup` and `reallocarr`. `libminc` does not have
  `strtonum`, `reallocarray`, `explicit_memset` and `consttime_memequal`.
  The kernel cannot use the calls that allocate memory.

## Defects that the review found

The review read the banned calls and the string code near them in the
kernel, the servers, the file systems and the libraries, and in some
commands. The `regress` suite has a check for each defect: `vfs_path_len0.c`,
`ds_publish.sh` (defects 2 and 3), `isofs_link.sh` and `mail_tmpfile.sh`.
This list gives the code before the fix.

1. **VFS, a path with the length 0** (`copy_path()` and `fetch_name()` in
   `minix/servers/vfs/utility.c`). The length comes from the user process.
   The code tests `dest[len - 1]`. For the length 0, this is the byte before
   the buffer. If that byte is 0, `copy_path()` gives `OK` and VFS uses the
   old contents of the stack as the path. The fix is to refuse the length 0.
2. **DS, a publish that fails** (`do_publish()` in
   `minix/servers/ds/store.c`). When the copy from the caller fails, DS
   frees the data of the entry. If the entry was in use, it stays in use
   with a pointer to free memory. Also, DS does not refuse a string with the
   length 0. Only the error of the kernel for a copy of 0 bytes keeps DS from
   a write to the byte before the buffer.
3. **DS, a key without a NUL** (`get_key_name()` in the same file). DS puts
   the NUL at the end of its buffer, not at the end of the bytes that it
   got. A key without a NUL thus includes old bytes of the stack.
4. **isofs, names of Rock Ridge** (`minix/fs/isofs/susp_rock_ridge.c`). The
   names on the disk do not have a NUL at the end. `strlcpy` and `strlcat`
   read the source to its NUL, thus they read past the entry, and can read
   past the block. Also, the length check of a link component does not
   count the 2 bytes of its header. And `readlink(2)` of a link that isofs
   refused used a null pointer. This code has the "safe" calls and is not
   safe.
5. **`mail`, the temporary file** (`minix/commands/mail/mail.c`). The program
   is set-user-ID root. It makes a name with `mktemp`, and later opens it in
   `/tmp` with `fopen(name, "w")`. This open follows a link that another
   user made. The name is random, thus the attack is difficult, but
   `mkstemp` removes it.

These items are not memory errors. They are open:

* `minix_mount()` (`minix/lib/libc/sys/mount.c`) uses `strtok` on a static
  string. `strtok` changes the string, thus the second mount of a process
  searches only `/service/`.
* `devmand` continues with a path that has no value when it cannot read an
  event (`handle_event()`).

## Rules for MINIX-CS code

### The calls

| Do not use | Use | Notes |
|---|---|---|
| `gets` | `fgets`, `getline` | |
| `strcpy`, `stpcpy` | `strlcpy` | The source must have a NUL |
| `strcat` | `strlcat`, or one `snprintf` for the full string | `snprintf` is better for a path of more than two parts |
| `sprintf`, `vsprintf` | `snprintf`, `vsnprintf`, or `asprintf` in programs | |
| `strncpy`, `strncat` | `strlcpy`, `strlcat` | `strncpy` is permitted for a field of a fixed size that has no NUL, for example on a disk. A comment must tell this |
| `atoi`, `atol`, `atoll` | `strtonum` | `strtoi` or `strtou` for a base that is not 10 |
| `sscanf`, `fscanf` with `%s` or `%[` | The same with a width, or `strsep` | |
| `mktemp`, `tmpnam`, `tempnam` | `mkstemp`, `mkdtemp` | |
| `strtok` | `strsep`, or `strtok_r` | |
| `malloc(n * size)`, `realloc(p, n * size)` | `calloc`, `reallocarray` | Only where `n` is not a constant |
| `rand`, `random` | `arc4random_uniform`, `arc4random` | A test that needs the same numbers again keeps `random` with a seed |
| `memset` of a secret before `free` or `return` | `explicit_memset` | The compiler can remove the `memset` |
| `memcmp` of a secret | `consttime_memequal` | |
| `system`, `popen` with data from outside | `posix_spawn`, or `fork` and `execve` | The shell reads the data as commands |

`alloca` and arrays with a variable length are not permitted in services
and in the kernel, where the stack is small.

### The result

`strlcpy`, `strlcat` and `snprintf` cut a string that is too long. In
MINIX-CS code, approximately 150 of 170 calls of `strlcpy` and `strlcat` do
not use the result. A string that is cut can be the name of a different
file or service. Thus:

* For a path, a label, a key, a user name or a command, compare the result
  with the size, and give an error (`ENAMETOOLONG` or `E2BIG`).
* For text that only a person reads (a log line, a title), the cut is
  permitted. Write `(void)` before the call.
* The size is `sizeof(array)`. If the destination is a pointer, the function
  gets the size as an argument. `sizeof(pointer)` is a defect.

### `strlen` and data from outside

`strlen` is correct for a string that the same program made, or that a
check found to have a NUL. It stays in these places: a change to `strnlen`
there gives no safety and can hide a defect.

Data from outside does not have this property. Outside is:

* a message or a grant from another process;
* a block of a disk, a packet, a descriptor of a device;
* the output of a file or a service with less privilege.

For this data:

1. Refuse a length of 0 and a length that is larger than the buffer.
2. Copy the bytes with the length (`sys_safecopyfrom`, `memcpy`).
3. Make sure that there is a NUL in these bytes: `memchr`, or `strnlen` with
   the length. Refuse the data if there is none. If the format has no NUL,
   as in isofs, add it after the last byte that was copied.
4. After this step, `strlen`, `strlcpy` and `strcmp` are correct.

Do not use `strlcpy` for step 2: it reads the source to its NUL.

`memcpy` is not banned. Its length must come from the size of the
destination or from a check in the same function.

### Imported code

| Code | Rule |
|---|---|
| NetBSD, FreeBSD, `external`, `crypto`, `sys`, lwIP, ACPICA, X11 | Do not edit it for this design. Give it the protection of the next section. Take fixes from the upstream project. Correct a real defect in the file, with a test, and send it upstream |
| MINIX-CS changes in imported files (`__minix` blocks) | The rules for MINIX-CS code apply to the changed lines |
| Shims (`libfbsdkpi`, `liblinuxkpi`, `libnbkpi`, `libi915kpi`) | MINIX-CS code. They keep the names that the imported drivers use |
| `minix/tests` | The rules apply to new code and to files that change for another reason. A test that examines `strcpy` keeps it |

There are two reasons not to edit imported code. The changes make each
update of the import more difficult. And 2282 calls without a review of each
site can make new defects: a string that is cut has no error message.

## Protection from the compiler and libc

### The compiler refuses the banned calls

A clean directory sets `SAFE_CALLS=yes` in its `Makefile.inc`.
`share/mk/bsd.sys.mk` then defines `_MINIX_SAFE_CALLS`, and the headers of
libc declare each banned call again with
`__attribute__((__unavailable__("use strlcpy")))`. A call is then an error
with a clear text.

* A test with the Clang 13 cross compiler shows the error, also with
  `-fno-builtin` (which the services use) and with `-w`.
* The attribute `deprecated` is not sufficient: `CLANG13_NOERROR` makes it
  a warning, and nobody reads the warnings of a full build.
* The `ssp` headers replace `strcpy` with a macro. With `SAFE_CALLS`, they
  must not do this for the banned calls, because the macro hides the
  attribute.
* The link warnings of OpenBSD are not the primary method. MINIX-CS links
  programs with `--fatal-warnings` when `WARNS` is more than 0, thus a
  warning for `strcpy` in libc stops the build of imported programs. They
  can come later, after a list of the imported programs that need an
  exception.

### The stack protector and `_FORTIFY_SOURCE`

libc has the functions of both (`lib/libc/ssp`,
`lib/libc/misc/stack_protector.c`). `share/mk/bsd.own.mk` sets `USE_SSP` and
`USE_FORT` to `no` for MINIX. The makefiles of OpenSSH, bind, dhcp, `fetch`,
libarchive and the network servers ask for `USE_FORT`, but the assignment
in `bsd.own.mk` wins.

This is the largest gain for imported code: no source file changes. The
parts to do:

1. **A random cookie.** `__guard_setup()` uses the same constant value in
   each process on MINIX, because MIB does not have `kern.arandom`
   (`KERN_ARND`). Add this node to MIB, with data from the random number
   driver, and remove the `__minix` blocks of `__guard_setup()`. The
   constant stays as the value for processes that start before the driver.
   `arc4random(3)` can use the same node. On MINIX it reads `/dev/urandom`
   and ignores an error. After an error in a parent and in its child, both
   continue with the same numbers. This is a possible cause of the open
   issue of `arc4random(3)` after `fork(2)` in `roadmap.md`.
2. **Programs and libraries.** Permit `USE_SSP` and `USE_FORT` for programs.
   Use `-fstack-protector-strong`, as OpenBSD does.
3. **Services.** `libminc` has the failure function of the stack protector,
   but not the `*_chk` functions. Add them. A failure must call `panic()`,
   so that RS starts the service again and the log has the name.
4. **The kernel.** It uses `-fno-stack-protector`. This is a later step: the
   cookie must have a value before the first C function that checks it, and
   the entry code must not use it.

Measure the IPC benchmarks before and after steps 3 and 4. If the cost is
more than 2 %, use the protector only for the services that read data from
outside: the file systems, the network services and the drivers of
removable devices.

### New functions

* libc: `recallocarray`, `freezero` and `explicit_bzero`, from OpenBSD.
  Ported programs look for these names. OpenSSH has its own copies.
* `libminc`: `strtonum`, `reallocarray`, `explicit_memset` and
  `consttime_memequal`, from the files that libc uses.

### `%n`

OpenBSD stops a program that uses `%n` in `printf`. MINIX-CS keeps `%n` for
now: the C standard has it, and programs for Debian and pkgsrc can use it.
The compiler option `-Wformat=2` finds format strings that are not
constant. It is on for `WARNS` more than 3. Make it an error in the
directories with `SAFE_CALLS`.

## Stages

Each stage is one or more commits, and the tests pass after each stage. A
commit changes one directory. The commit does not mix this work with other
changes, so that a review can compare each site.

1. **The defects.** The five defects are corrected, with a check for each
   in the `regress` suite. The two other items above are open. This stage
   does not need the other stages.
2. **The gate.** Add `SAFE_CALLS` and the declarations. Add a check that a
   file with `strcpy` does not compile. Add the functions to libc and
   `libminc`.
3. **The kernel, servers, file systems, drivers and libraries** (71 banned
   calls). For each site, also examine the source of the data and the
   result of the call. Set `SAFE_CALLS` for each directory.
   New services and drivers set it from their first commit.
4. **The stack protector and `_FORTIFY_SOURCE`** for programs and
   libraries, with the random cookie. A guest program that writes past a
   buffer must stop with the message of `__chk_fail()` or
   `__stack_chk_fail()`. Two processes must have different cookies.
5. **The commands** (204 banned calls in `minix/commands`, `minix/usr.bin`
   and `minix/usr.sbin`). Start with the set-user-ID programs (`at`,
   `crontab`, `lpd`, `mail`), then `cron`, `devmand`, `minix-service`,
   `fetch` and the disk tools. `cawf` and `part` have the most calls.
   Before the work on an old command (`cawf`, `zmodem`, `backup`,
   `compress`, `lpd`), decide if it stays: to remove a program that nobody
   uses is better than to repair it.
6. **The services with the stack protector**, then the kernel, with the
   measurements.
7. **The "review" calls** of the MINIX-CS code (188), and the guest programs
   of the harness.

Stage 3 touches files that other work also changes (VFS locks, UFS,
threads of the services). Do each directory when no other branch changes
it.

### Tests

* The `smoke` and `regress` suites for each stage. The `posix` suite for the
  stages that change VFS, the file systems or libc.
* A long input for each changed interface: the largest name that fits must
  work, and one byte more must give the error, not a short name.
* For the file systems, a small image with bad names (no NUL, length 0,
  length past the block).

## Sources

* OpenBSD source: `lib/libc/string` (`strcpy.c`, `strcat.c`, `stpcpy.c`,
  `strlen.c`, `strlcpy.3`, `strncpy.3`), `lib/libc/stdio` (`sprintf.c`,
  `vfprintf.c`, `printf.3`, `tmpnam.c`), `lib/libc/stdlib` (`rand.c`,
  `random.c`, `malloc.3`, `atoi.3`), `lib/libc/Makefile.inc`,
  `sys/lib/libkern/libkern.h`,
  `sys/sys/systm.h`, `share/man/man9/malloc.9`, `share/man/man9/style.9`
  (<https://github.com/openbsd/src>, read on 2026-12-21).
* `clang-local(1)`: <https://man.openbsd.org/clang-local.1>
* OpenBSD innovations: <https://www.openbsd.org/innovations.html>
