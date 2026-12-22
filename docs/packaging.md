# Packages and updates: design

This document tells how MINIX-CS gets packages: for the base system and for
other software, with one tool. The tool is `pkg`, the package manager of
FreeBSD. The port is not started, and `pkg` did not run on MINIX-CS yet. The
section "Decisions" lists what the owner of the project must select.

## Goals

* A computer installs, updates and removes software with `pkg`, also the base
  system.
* A build uses packages that exist, and compiles only what changed.
* A CI system builds, tests, signs and publishes the packages.
* An image and an installed disk have the same packages, and can be updated.

## The parts today

| Part | State |
|---|---|
| Base system | NetBSD sets (`minix-base`, `minix-comp`, `xbase` and others). `minix-install` copies the running system and adds sets from a USB stick or a web server. An installed system has no update |
| Other software | `pkg_add` of 2013 is in the tree, and old scripts for `pkgin` (`etc/usr/Makefile`). No build in the harness makes pkgsrc packages |
| Large programs in the base build | X11, LLVM, OpenSSL, bash and others. Qt and LXQt will come |
| Libraries that `pkg` needs | zlib, bzip2, xz and OpenSSL 3.5 are there. libarchive is 2.8.4, too old. zstd is not there |

The sets do not know their dependencies, and nothing records which files a
computer has. This is why they cannot give an update.

## The tool

`pkg` 2.9.4 (November 2026). It is a project of its own
(github.com/freebsd/pkg), not a part of the FreeBSD source tree. FreeBSD 15.2
recommends an installation with it for the base system. It has what this design
needs:

* Dependencies, also on shared libraries, and a database of all files.
* Signed catalogues, and more than one repository.
* A merge of changed configuration files. If the merge fails, the new file
  gets the suffix `.pkgnew`.
* Installation to a different root (`pkg -r /mnt`), for images and the
  installer.
* Builds on Linux: its CI uses Ubuntu 24.04. Thus a build host can make
  MINIX-CS packages and catalogues without MINIX-CS.
* SQLite, Lua, libelf, libfetch and libucl are in its source tree.

### What the port needs

| Work | Reason |
|---|---|
| libarchive 3.x and zstd in the base | `pkg` compresses with zstd. `tar` and `cpio` of the base use libarchive too: test them |
| An entry for MINIX-CS in the ABI code of `pkg` | `pkg_abi.c` and `pkg_elf.c` have a fixed list of systems. The change is small. Offer it to the `pkg` project |
| CA certificates in the base | The base has none, and `https` needs them |
| `pkg` as a static program | An update can replace the C library while `pkg` runs |

MINIX-CS programs already have an ELF note with the name `Minix`, from which
`pkg` can read the system. The number in the note is 3.4.0 for all builds. It
gets a number of its own: the ABI is then `MINIX-CS:1:amd64`. The number
changes when all other software must be compiled again.

## The packages of the base system

FreeBSD has the same problem and a solution: a list gives each file of the
base a package. MINIX-CS does the same with its set lists.

* The second column of `distrib/sets/lists` is the package name. In the lists
  of MINIX it is always the name of the set. The NetBSD lists in the same tree
  have finer names (`base-util-bin`, `base-bind-shlib`). They know 86 % of the
  files of `minix-base` and 54 % of `minix-comp`.
* A table joins these names into approximately 40 packages. More packages
  make more work and give no advantage.

| Group | Packages, for example |
|---|---|
| Must be together | `minix-kernel` (the kernel and the boot modules), `minix-services`, `minix-libc`, `minix-runtime` (sh, init, the commands) |
| Useful alone | `minix-openssl`, `minix-openssh`, `minix-bind`, `minix-dhcp`, `minix-ufs`, `minix-dtrace`, `minix-openrc`, `minix-locales`, `minix-man` |
| Compiler | `minix-clang`, `minix-binutils`, `minix-headers` |
| X11 | `minix-xorg-server`, `minix-xorg-libs`, `minix-xorg-fonts`, `minix-xorg-programs` |
| Sets (packages with only dependencies) | `minix-set-minimal`, `minix-set-base`, `minix-set-devel`, `minix-set-x11` |

The lists and the table stay in this repository: a commit that adds a file
also gives it a package. The build fails if a file has no package.

A package keeps its version if its contents are equal to the last published
package. FreeBSD does this in `update-packages`. A computer then downloads
only the packages that changed.

This works only if equal sources give equal files. Two builds of
2026-12-22 from different worktrees, with 17 changed files in the sources,
show that MINIX-CS is near this:

| Set | Files | Different | Causes |
|---|---|---|---|
| `minix-base` | 3096 | 10 | The changed services; the path of the worktree in `libdtrace`; the time of the compilation in `usb_hub` (`__TIME__`); the date and the build options in `/etc/release` |
| `minix-comp` | 2599 | 15 | The path of the worktree, in `clang`, `as` and generated headers |

The build must use one path for the sources (the container can mount each
worktree at `/usr/src`), and the date of the commit in place of the time of the
build. Without this, `clang` (116 MB) is a new download after each build.

The size is not a problem. With zstd, `minix-base` has 96 MB (254 MB as the
harness makes it now) and `minix-comp` 45 MB (82 MB).

## Updates on a running system

`pkg` writes a new file next to the old one and renames it. A program that
runs keeps its old file. This is sufficient for most packages: `pkg upgrade`,
then a restart of the daemon.

MINIX-CS has one difference to FreeBSD. System calls are messages between the
C library and the servers. If a commit changes the format of a message, a new
C library does not work with the old servers, and also not the opposite. The
FreeBSD order (kernel, restart, then the programs) is thus not safe.

* A number in one header, `MINIX_INTERFACE`, counts these changes. The
  packages of the first group provide and need `minix-interface-N`, so `pkg`
  does not install a mix. A harness check fails if the message headers change
  and the number does not.
* The command `minix-update` hides the difference:

| Update | What `minix-update` does |
|---|---|
| Same interface | `pkg upgrade` on the running system. It tells the user to restart if the kernel or a boot module is new |
| New interface | Downloads all packages. At the next start, before the daemons, it installs them and starts the computer again |

`minix-update` is a static program and calls `reboot(2)` itself: after the
installation, no new program can run until the restart. For the same reason,
the packages of the first group have no shell scripts. `pkg` can run Lua
scripts in its own process.

### The kernel

`/boot` is a partition of its own, and is not mounted. The kernel package has
its files in `/usr/libdata/kernel/VERSION`. A step after the installation
copies them to `/boot/minix/VERSION` and writes the GRUB menu, with the last
version as a second entry.

### If an update fails

* Same interface: start the old kernel from the menu, then install the old
  packages from `/var/cache/pkg`.
* New interface: the old kernel does not work with the new programs. Start the
  USB image, and install the old packages with `pkg -r`.
* With ZFS (`zfs.md`): a snapshot before each update, and an entry in the menu
  for it. This is the full solution.

## Images and the installer

1. The harness makes the images with `pkg -r` in place of the sets. The
   system in the image then has the database of its packages.
2. `minix-install` copies the running system, thus also the database: the
   installed system can be updated.
3. `minix-install` adds packages in place of sets, from the USB stick or from
   the repository. The questions stay the same.

The sets stay until the images and the installer do not need them.

## Other software

`pkg` is the tool that installs. The recipes that build the software are a
separate choice:

| Recipes | For | Against |
|---|---|---|
| FreeBSD ports | A large collection, made for `pkg` | They need FreeBSD: its `make`, its C library, a FreeBSD system that runs the build. MINIX-CS has the C library and `make` of NetBSD |
| pkgsrc | Made for many systems, has a MINIX platform file, its patches are for the NetBSD C library, has cross builds | Its packages are for `pkg_add`. Its guide tells that cross builds work only for NetBSD. Its MINIX part was not tested with MINIX-CS on amd64 |
| Own recipes | Simple for some packages | Each new program is our work |

Recommendation: pkgsrc, at a fixed commit, with our changes as an overlay.

* pkgsrc has an interface for other package formats (`mk/pkgformat`). We add
  the format of `pkg`: the file list of pkgsrc becomes a manifest. Only the
  native format uses this interface now, so this work has a risk. If it is too
  large, a program converts the finished packages.
* Cross builds on Linux first. Software that cannot be cross-compiled builds
  on a MINIX-CS node in QEMU.
* The packages install in `/usr/pkg`, not in `/`.
* First packages: the libraries for LXQt (GLib, D-Bus), then Qt and LXQt,
  `git`, `cmake`, `python`. If Qt is a package, the base build never compiles
  it.

FreeBSD packages (binary) do not run on MINIX-CS.

## Faster builds

The times of today, amd64 SMP with 16 jobs, on the development computer:

| Build | Time |
|---|---|
| Nothing in the cache | 42 min |
| New worktree, tools and compiler cache there | 4 min 37 s |
| Nothing changed, all directories | 1 min 45 s |
| Only the kernel and services | 1 min 9 s |

The build cache already gives most of the gain on this computer. Packages help
in other places:

* **A new computer.** It downloads the build tools and the
  packages in place of 42 minutes of compilation.
* **Large software.** X11, LLVM, Qt and LXQt come from packages.
* **An image with a change in one service.** The harness builds the service
  and takes all other packages from the repository.

`mxh build --prebuilt` does this:

1. It finds the newest published commit that is in the history of the
   worktree. The catalogue has the commit of each build.
2. It compares the files with that commit. The rules of `services.py` tell
   if only the kernel and the services changed.
3. It then unpacks the packages as the system root, builds the changed
   directories, and makes the image.
4. A change in a header, a library or a makefile of the system gives a full
   build, as now. A wrong package is worse than a slow build.

The build tools (667 MB on the disk) are not a MINIX-CS package. The CI
publishes them as an archive, with the key of the build cache as its name.

## Repositories

Recommendation: a second repository, `minix-packages`.

| | This repository | `minix-packages` |
|---|---|---|
| Contents | The system, the set lists with the package names, `mxh build packages`, `mxh ci`, the source of `pkg` | The settings of the CI, the pkgsrc overlay, the list of packages to build, the published files |
| Changes | With each commit of the system | When a package gets a new version |

Reasons: the token for the upload has no access to the repository of the
system. A failed Qt build does not mark a commit of the kernel as
bad. And updates of recipes do not fill the history of the system.

Each published build has the commits of the two repositories.

## CI

The project has its own CI, on its own computer (decided). It has no limit on
the minutes, the disk or the time of a job, and no cost for each build. It
can be slower than a rented one.

### What runs the jobs

| | For | Against |
|---|---|---|
| `mxh ci`, started by a systemd timer | Uses the harness, which already builds, takes turns and tests. No server, no open port. It gets the work itself, so nobody outside can start a job | No web page with the jobs |
| Forgejo, Woodpecker or Buildbot | Web page, history, more than one build computer | A server with accounts, updates and an open port. It must learn which jobs are safe |
| The runner of GitHub Actions on our computer | Web page of GitHub | The jobs depend on GitHub. GitHub advises against it for public repositories: a pull request can run code on the computer |

Recommendation: `mxh ci`. It is a small addition to the harness, and the steps
of a job are the same commands that a developer uses. If there is a second
build computer later, Buildbot or Woodpecker can call the same commands.

### Triggers

The timer starts `mxh ci` each 10 minutes. It asks GitHub for the last commit
of `master` in the two repositories, and of nothing else. One job runs at a
time. If more commits come during a build, the next build takes the last one.

| Job | When | Work |
|---|---|---|
| `base` | When `master` changed | Build with `mxh`, make the packages, keep the old ones that are equal |
| `extra` | When a recipe or the ABI changed, after `base` | Build only these packages and those that depend on them |
| `test` | After each build | Install the packages on a new disk in QEMU, start it, update from the last published build, run the `smoke` suite |
| `publish` | One time each night | Sign and publish the last build that passed `test`, if it is new |

`mxh ci run` starts the jobs at once, and `mxh ci status` shows the last ones.
A job that fails publishes nothing: the last good release stays. It also opens
an issue in `minix-packages` with the end of the log, thus GitHub sends a
mail.

### The computer

The CI has a computer of its own (decided). No development work and no other
virtual machines run there. In this document it is the CI computer.

| Need | Minimum | Better |
|---|---|---|
| CPU | amd64, 8 threads, VT-x or AMD-V on in the firmware | 16 threads or more |
| Memory | 16 GB, with fewer jobs for LLVM and Qt | 32 GB or more |
| Disk | 250 GB SSD | 500 GB NVMe |
| Network | Connections out to GitHub and the sites of the source archives. No open port to the internet | SSH from the local network |
| Operation | Always on, no sleep, starts again after a power failure | |

These numbers are estimates, except for the size of a build. The disk has the
objects (3 to 6 GB), the compiler cache (30 GB or less), the source archives,
the work of the other packages (50 to 100 GB with Qt) and the last 14
releases (a few GB).

With 16 GB, the CI limits the jobs of large C++ software (`MXH_JOBS`,
approximately one job for each 2 GB), links one program at a time, and does not
run test nodes during such a build. This makes only these builds slower, and
they are rare: Qt builds again when its version, its recipe, a library below it
or the ABI number changes, not for each commit of the system.

The operating system is a Linux with long support, for example Debian or
Ubuntu LTS. The packages have the names of Debian:

| Package | For |
|---|---|
| `git`, `python3` (3.10 or later) | The harness |
| `podman`, `uidmap` | The build container. The compilers are in the container |
| `qemu-system-x86`, `qemu-utils`, `ovmf` | The test nodes, with BIOS and UEFI |
| `virtiofsd` | Shared directories of the nodes |
| `grub-common`, `grub-pc-bin`, `grub-efi-amd64-bin`, `xorriso`, `mtools` | The images with GRUB |
| `zstd`, `openssl`, `gh` | Archives, the signature, the upload |

`pkg` for the host is not in Debian. The harness builds it in a second
container, with a newer system than the build container (Ubuntu 18.04), whose
libarchive is too old.

A script in the harness, `harness/ci/setup`, does the setup. It needs root one
time: it makes the two accounts (`mxhci` for the builds, `mxhsign` for the
signature), gives `mxhci` access to `/dev/kvm`, installs the systemd units and
examines the needs of the table. A replacement computer uses the same script.

### The first build

The CI computer starts with an empty cache and builds all from the sources. Do
not copy the compiler cache or the build tools from a development computer:
they contain objects from worktrees with changes, and each release would
depend on them.

* This is one build. It takes 42 minutes with 16 threads on the development
  computer, thus 1 to 2 hours with 8 threads (estimate).
* The source archives and the X11 sources can come from a different computer,
  because a checksum or a git commit proves their contents. This is only
  faster, not necessary.
* Later builds use the cache of the CI computer: 2 to 5 minutes for the base
  on the development computer.
* The cache then goes the other way: the CI publishes the build tools, and a
  development computer can use them (see "Faster builds").

One time each month, a build with an empty cache checks that the release does
not depend on the cache. Its files must be equal to those of the usual build.

### Before the computer is there

These parts need no CI computer, and can be tested on the development
computer: `mxh ci` with a repository in a directory, `pkg` for the host, the
build of the packages, the test of an update in QEMU, and the signature with
a test key. The script `setup` can be tested in a Linux virtual machine. Only
the accounts, the true keys, the timer and the upload wait for the CI computer.

### Untrusted code

The repositories are public. Each person can open a pull request, and it must
not run on our computer.

* The CI gets only `refs/heads/master`. It never gets the branches of pull
  requests, and it has no webhook and no open port. There is no setting that
  a stranger could use.
* A change from outside runs only after a person of the project read it and
  put it on `master`. `master` accepts pushes only from the project.
* A pull request has thus no automatic test. If this is necessary later, use
  the free computers of GitHub for it, without secrets.

The source archives of other software are also code from outside, and their
build scripts run on the computer:

* A job has two parts. The first one downloads the archives and compares
  their checksums with the recipe. The second one builds in a container
  without a network.
* The container has only the sources and its object directory: no home
  directory, no key and no token. Podman runs without root.
* The tests run in QEMU.

## Hosting

A CI of our own does not need a server of our own for the files. The two are
separate choices.

| Place | Cost | Limits |
|---|---|---|
| GitHub Releases | None | 1000 files for each release, 2 GiB for each file, no limit on the total size or the traffic |
| Cloudflare R2 | 10 GB free, then 0.0185 dollars for each GB and month for new customers from January 2027. Traffic is free | Needs an account and a payment method |
| The CI computer | None | The upload speed of the connection. It needs a public address and an open port, and must always be on |
| A rented server | A monthly price | Needs updates and care |

Recommendation: GitHub Releases of `minix-packages`. The CI uploads the files.
The computer then has no open port, and users can download when it is off.
GitHub Actions is not used, thus its limits have no effect.

The address `releases/latest/download/` always gives the newest release, thus
`pkg` has one fixed address, and a new release replaces the old one in one
step. Each release has all packages, and old releases stay for a return to an
earlier version. Two details need a test:

* GitHub changes some characters in file names. The publish job must check
  that each name stays the same.
* A release that appears between the catalogue and the download gives a
  missing file or a wrong checksum. `minix-update` then gets the catalogue
  again.

The computer keeps the last 14 releases, and serves them in the local network
for the nodes and test computers.

If there are more than 1000 packages, or if GitHub adds a limit, move to R2 or
to a server. Only the address in one file changes, and an update of the base
can change it.

## Signatures

The computer of a user trusts the keys in `/usr/share/keys/pkg`, a directory
of the base. `pkg` checks the signature of the catalogue, and the catalogue
has the checksum of each package. An unsigned repository is not accepted,
except on the USB image and in the harness.

* **Two keys from the start.** The daily key signs each release. The second
  key is not on a computer that has a network, and signs nothing. All systems
  know both. If the daily key is lost or stolen, the second one signs an
  update that removes it.
* **The daily key is on the CI computer, in the account `mxhsign`.** This
  account only signs and publishes. `pkg repo` can call a program to sign
  (`signing_command`). It gives this program only a checksum, thus the
  account of the builds never sees the key. The program signs only a build
  that passed the tests.
* **`mxhsign` also has the token for the upload.** The token is for releases
  and issues of `minix-packages` only, and has an end date. A person with a
  stolen token cannot make a valid catalogue.
* **The key is made on the CI computer** and never leaves it. A copy is not
  necessary: if the computer breaks, the second key signs the change to a new
  daily key.
* Separate accounts protect the key only if the other accounts cannot become
  root. `mxhci` and the accounts that agents use are not in the groups `sudo`,
  `lxd` and `docker`. Only the owner has root access.
* The development computer never has a release key. Its tests use a test key,
  which no released system trusts.

## License

The packages contain software with the GPL (bash, binutils) and the CDDL
(DTrace, later ZFS). Who publishes the binaries must also offer the sources.
Each package has its license in the manifest. Each release keeps the source
archives that the build downloads, and the commit of this repository.

## Debian

The north star is Debian/MINIX-CS, which has `dpkg` and APT (`roadmap.md`).
`pkg` does not replace this goal. It gives MINIX-CS updates now, and Debian
needs a different C library and all its own packages in each case. The division
of the base into packages, the interface number, the CI and the signatures
help Debian also. The recipes and the `pkg` files do not.

Debian/MINIX-CS is then a second system on the same kernel and servers, and
not an update of an installed MINIX-CS.

## Decisions

Decided: the project runs its own CI, not GitHub Actions, on a computer that
does only this.

These choices are open, and belong to the owner of the project. Nothing that
needs an account, a repository, a token or a key starts without a yes.

| No. | Question | Recommendation |
|---|---|---|
| 1 | Does `pkg` replace the plan with sets and `pkgin`, with Debian as a later and separate system? | Yes |
| 2 | Recipes for other software: pkgsrc or FreeBSD ports? | pkgsrc |
| 3 | A second public repository, `minix-packages`? | Yes |
| 4 | What runs the jobs? | `mxh ci` with a timer, no CI server |
| 5 | Where do users download the packages? | GitHub Releases, no cost |
| 6 | Who has the keys? | The daily key in a separate account of the CI computer, the second key offline with the owner |
| 7 | How often is there a release? | One channel, each night, only if the tests pass. A slower channel when there are other users |

The setup of the CI computer needs root one time.

## Steps

Steps 1 to 5 need no decision except number 1, and no account.

| Step | Work | Test |
|---|---|---|
| 1 | Equal builds: one source path, the date of the commit | Two worktrees with the same commit give the same files |
| 2 | libarchive 3.x, zstd, CA certificates, then `pkg` on Linux and on MINIX-CS | `pkg` installs, updates and removes a test package on a node. The tests of `tar` and `cpio` |
| 3 | Package names in the set lists, `mxh build packages` | Each file is in one package. A system from packages is equal to a system from sets |
| 4 | Images and `minix-install` with packages | The `install` suite. `pkg check` finds no changed file |
| 5 | `minix-update`, the interface number, the kernel in `/boot` | Updates between two builds with the same and with a new interface. A power failure during an update |
| 6 | `mxh ci` with a local repository on the development computer; then the CI computer, `minix-packages`, the signatures and the releases | A node updates from the published release. It refuses a changed package and a wrong key. The account of the builds cannot read the key. A commit on a different branch does not start a job |
| 7 | `mxh build --prebuilt` | The image is equal to the image of a full build |
| 8 | The `pkg` format for pkgsrc, then the first packages, then Qt and LXQt | A node installs `git` and clones a repository |

Step 1 also makes the compiler cache better, and is of use alone. Step 7 can
start after step 3 with a local repository. Step 8 depends only on step 2 and,
for publishing, on step 6.

## Risks

* The largest unknown is step 8: this design did not try pkgsrc for MINIX-CS
  on amd64, and the number of programs that need work is not known.
* An update with a new interface has no simple way back until ZFS is there.
* `pkg` keeps its database in SQLite, which needs file locks and `fsync(2)`.
  `fsync(2)` does not empty the write cache of a disk (`roadmap.md`), thus a
  power failure can damage the database. Correct this before step 5.
* A system that runs from RAM has little space for downloads. `minix-update`
  is for installed systems.
* The CI is one computer. If it breaks, there are no new packages until the
  setup runs on a different one. Users can still download the last release.
