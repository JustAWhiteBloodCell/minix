# Packages and updates: design

This document tells how MINIX-CS gets packages: for the base system and for
other software, with one tool. The tool is `pkg`, the package manager of
FreeBSD. The harness makes packages of the base system (`mxh build packages`).
`pkg` runs on MINIX-CS (`external/bsd/pkg`), and no package is published yet. The section
"Steps" gives the state, and "Decisions" lists what the owner of the project
must select.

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
| Libraries that `pkg` needs | zlib, bzip2, xz, zstd 1.6, libarchive 3.8 and OpenSSL 3.5 are in the base |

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
| libarchive 3.x and zstd in the base | `pkg` compresses with zstd. `unzip` and `pkg_add` use libarchive too: test them. `tar` and `cpio` of the base are `pax`, which does not use it |
| An entry for MINIX-CS in the ABI code of `pkg` | `pkg_abi.c` and `pkg_elf.c` have a fixed list of systems. The change is small. Offer it to the `pkg` project |
| CA certificates in the base | The base has none, and `https` needs them |
| `pkg` as a static program | An update can replace the C library while `pkg` runs |

MINIX-CS programs already have an ELF note with the name `Minix`, from which
`pkg` can read the system. The number in the note is 3.4.0 for all builds, thus
the ABI is `MINIX-CS:3:amd64`. The first number must change when all other
software must be compiled again.

The changes of `pkg` are in `harness/pkg/minix-cs.patch`. One of them is
necessary for dependencies: `pkg` installs the package of a shared library only
on systems that it knows.

## The packages of the base system

FreeBSD has the same problem and a solution: a list gives each file of the
base a package. In MINIX-CS, this is `distrib/packages/base.rules`. A rule is
a pattern for paths, and the first rule that matches gives the package. The
set lists stay as they are: patterns for directories and programs need
approximately 200 lines, and the lists have 20 000 files.

There are 46 packages. More packages make more work and give no advantage.

| Group | Packages, for example |
|---|---|
| Must be together | `minix-kernel` (the kernel and the boot modules), `minix-services`, `minix-libs`, `minix-runtime` (sh, init, the commands) |
| Useful alone | `minix-openssl`, `minix-openssh`, `minix-bind`, `minix-dhcp`, `minix-ufs`, `minix-zfs`, `minix-dtrace`, `minix-openrc`, `minix-i18n`, `minix-man` |
| Compiler | `minix-clang`, `minix-binutils`, `minix-devel` |
| X11 | `minix-xorg-server`, `minix-xorg-libs`, `minix-xorg-fonts`, `minix-xorg-programs` |
| Sets (packages with only dependencies, not made yet) | `minix-set-minimal`, `minix-set-base`, `minix-set-devel`, `minix-set-x11` |

The rules are in this repository: a commit that adds a file also gives it a
package. `mxh build packages` stops if a file has no package.

A package keeps its version if its contents are equal to the last published
package. FreeBSD does this in `update-packages`. A computer then downloads
only the packages that changed.

This works only if equal sources give equal files. The harness thus replaces
the path of the checkout in the files, and gives them the date of the commit in
place of the time of the build. Two builds of one commit in different
directories then have 19 404 equal files, except `clang` and
`llvm-symbolizer`: Clang puts the path of the source in the names of some C++
functions. The CI thus builds always in the same directory.

The size is not a problem. All 46 packages, with X11, have 185 MB. The largest
are `minix-clang` (30 MB) and `minix-xorg-fonts` (28 MB).

## Updates on a running system

`pkg` writes a new file next to the old one and renames it. A program that
runs keeps its old file. This is sufficient for most packages: `pkg upgrade`,
then a restart of the daemon.

MINIX-CS has one difference to FreeBSD. System calls are messages between the
C library and the servers. If a commit changes the format of a message, a new
C library does not work with the old servers, and also not the opposite. The
FreeBSD order (kernel, restart, then the programs) is thus not safe.

* A number in `distrib/packages/interface` counts these changes. The kernel
  package provides `minix-interface-N`, and `minix-services`, `minix-libs` and
  `minix-runtime` need it, so `pkg` does not install a mix: an upgrade to a new
  interface also upgrades the kernel. `pkg` ignores a requirement that no
  package provides, thus each release has all packages of the system. The
  file also has the digest of the message headers, and `mxh build packages`
  stops if the headers change and the file does not.
* The command `minix-update` hides the difference:

| Update | What `minix-update` does |
|---|---|
| Same interface | `pkg upgrade` on the running system. It tells the user to restart if the kernel or a boot module is new |
| New interface | Downloads all packages and writes `/var/db/minix-update.pending`. At the next start, `/etc/rc` runs `minix-update -b` before the daemons: it installs the packages from the cache, copies the kernel and starts the computer again |

After the installation, no new program can run until the restart. All
programs of the base are static: `minix-update -b` copies the programs that it
needs after `pkg upgrade` (`cp`, `mount`, `reboot` and others) to `/tmp`
first, and uses these copies. For the same reason, the packages of the first
group have no shell scripts. `pkg` can run Lua scripts in its own process.

`minix-update` is a shell script (`minix/commands/minix-update`). The
`update` suite of the harness tests the two cases on a disk image from
packages.

### The kernel

The kernel package has its files in `/boot/minix/.temp` of the root file
system. After `pkg upgrade`, `minix-update` copies them to the directory that
GRUB starts the kernel from, and keeps the earlier files with the suffix
`.old`:

* An installed system: `/minix` of the `/boot` partition. The partition is
  not mounted: `minix-update` mounts it for the copy.
* A disk image: `/boot/minix_default` of the root file system.

Plan: a directory for each version, and the GRUB menu with the last version as
a second entry.

### If an update fails

* Same interface: start the old kernel from the menu, then install the old
  packages from `/var/cache/pkg`.
* New interface: the old kernel does not work with the new programs. Start the
  USB image, and install the old packages with `pkg -r`.
* With ZFS (`zfs.md`): a snapshot before each update, and an entry in the menu
  for it. This is the full solution.

## Images and the installer

1. The harness makes the images with `pkg -r` in place of the sets
   (`--from-packages`). The system in the image then has the database of its
   packages.
2. `minix-install` copies the running system, thus also the database: the
   installed system can be updated.
3. `minix-install` adds packages in place of sets, from the USB stick (the
   directory `packages`). The questions stay the same. Packages from the
   repository on the network are not done.

The sets stay until the images and the installer do not need them. The
images of the nodes and of the network boot come from the sets.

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

The ports of `minix/ports` (the X server 26.1, Mesa and their libraries) are
the first own recipes. `mxh build packages --with-ports` makes a package of
each port. The files of a port replace the files of the base system with the
same path, thus no two packages have the same file.

FreeBSD packages (binary) run on the FreeBSD compatibility layer
(`freebsd-compat.md`), in `/compat/freebsd`. The package `freebsd-runtime`
(`mxh build packages --with-freebsd`) gives the FreeBSD run time there and
the command `freebsd-pkg`, which installs FreeBSD packages from
`pkg.FreeBSD.org`, for example `freebsd-pkg install lxqt`.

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

`mxh build --prebuilt` does this (`harness/mxh/prebuilt.py`):

1. It finds the newest published release whose commit is in the history of
   the worktree and whose build had the same options (X11). Each release has
   the record of its build, `build.json`.
2. It compares the files with that commit. If a file changed that is not a C
   or assembler file of the kernel and the services, it makes a full build.
   A changed header also gives a full build, because the harness does not
   know which programs of the release include it. A wrong package is worse
   than a slow build.
3. It installs the packages of the release as the destination directory of
   the build, and writes the METALOG from the owners and the modes of the
   packages. The boot image and the boot RAM disk take some programs from
   object directories (`init`, `sh`, `mount`): these did not change, so the
   harness copies the installed programs there.
4. It builds the kernel and the services, and makes the sets and the image,
   as a build of only the kernel and the services.

In a new worktree with the build tools in the cache, this takes 2 minutes in
place of 30 to 60 minutes.

The build tools (667 MB on the disk) are not a MINIX-CS package. The CI
publishes them as an archive, with the key of the build cache as its name.

## Repositories

The base system needs only this repository. For the recipes of other software
(step 8), the recommendation is a second repository, `minix-packages`.

| | This repository | `minix-packages` |
|---|---|---|
| Contents | The system, the package rules, `mxh build packages`, the jobs of the CI, the source of `pkg` | The pkgsrc overlay, the list of packages to build |
| Changes | With each commit of the system | When a package gets a new version |

Reasons: a failed Qt build does not mark a commit of the kernel as bad, and
updates of recipes do not fill the history of the system.

Each published build has the commits of the two repositories.

## CI

The project has its own CI, on its own computer (decided). It has no limit on
the minutes, the disk or the time of a job, and no cost for each build. It
can be slower than a rented one.

### What runs the jobs

Jenkins, on the CI computer (`harness/ci`). It has a web page with a button
that starts a build, the list of the builds, and their files. Its job uses the
same `mxh` commands as a developer: a build, the images, the tests.

The packages add these stages to the job, after the build:

| Stage | When | Work |
|---|---|---|
| Packages | Each build | `mxh build packages`, and the `packages` suite. The repository stays on the computer between the builds, thus a build replaces only the packages that changed |
| Update test | Each build | Install the packages of the last release on a new disk in QEMU, update to the new ones, run the `smoke` suite |
| Publish | Each night, and only for `master` | Sign and publish the last build that passed the tests, if it is new |

A second job builds the other software. It runs when a recipe or the ABI
changes, and builds only these packages and those that depend on them. A build
that fails publishes nothing: the last good release stays.

A build of a different branch must not change the repository of `master`: only
builds of `master` write to it.

### The computer

The CI has a computer of its own (decided). No development work and no other
virtual machines run there. In this document it is the CI computer.

| Need | Minimum | Better |
|---|---|---|
| CPU | amd64, 8 threads, VT-x or AMD-V on in the firmware | 16 threads or more |
| Memory | 16 GB, with fewer jobs for LLVM and Qt | 32 GB or more |
| Disk | 250 GB SSD | 500 GB NVMe |
| Network | Connections out to GitHub and the sites of the source archives. The web server of the packages, in the local network only. No open port to the internet | SSH from the local network |
| Operation | Always on, no sleep, starts again after a power failure | |

These numbers are estimates, except for the size of a build. The computer of
the project is a virtual machine with 8 threads, 15 GB and KVM.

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
| `zstd`, `openssl` | Archives, the signature |

`pkg` for the host is not in Debian. The harness builds it in a second
container, with a newer system than the build container (Ubuntu 18.04), whose
libarchive is too old.

`harness/ci/setup.sh` does the setup of Jenkins. The signature needs one more
account, `mxhsign` (see "Signatures"). To make it needs root one time.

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

### Untrusted code

The repositories are public. Each person can open a pull request, and it must
not run on our computer.

* The CI gets only branches of this repository. It never gets the branches of
  pull requests, and it has no webhook and no port that is open to the
  internet.
* A change from outside runs only after a person of the project read it and
  put it on a branch here. The repository accepts pushes only from the project.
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

Decided: the CI computer serves the packages itself, in the local network.

* The repository is a directory on the large disk, `/mnt/ci/pkg`. A small web
  server gives it to the network, read only, on a port of its own. Jenkins
  can restart or stop and the packages stay available.
* Each release is a directory of its own, with all packages:
  `/mnt/ci/pkg/amd64/RELEASE`. A package that did not change is a hard link
  to the file of the release before it, thus a release uses little space.
* `/mnt/ci/pkg/amd64/latest` is a link to the newest release. The publish job
  replaces the link in one step after all files are there, thus a reader never
  sees half of a release.
* The computer keeps the last 14 releases. An earlier version is available at
  the address of its release.
* A download that runs during a new release can get a catalogue of one release
  and a package of the next. `minix-update` then gets the catalogue again.
* The address is in one file, `/etc/pkg/MINIX-CS.conf` of the package
  `minix-pkg` (source: `external/bsd/pkg/etc/MINIX-CS.conf`). It is a
  configuration file: the user can change it, and `pkg upgrade` keeps the
  change.

The computer has no port that is open to the internet, thus only systems in
the local network can update. These places are possible if other people need
the packages. The packages, the catalogue and the signatures stay the same, and
only the address changes:

| Place | Cost | Limits |
|---|---|---|
| GitHub Releases | None | 1000 files for each release, 2 GiB for each file, no limit on the total size or the traffic. Needs a public repository and a token |
| Cloudflare R2 | 10 GB free, then 0.0185 dollars for each GB and month for new customers from January 2027. Traffic is free | Needs an account and a payment method |
| The CI computer, open to the internet | None | The upload speed of the connection. It needs a public address and an open port |
| A rented server | A monthly price | Needs updates and care |

## Signatures

The computer of a user trusts the keys in `/usr/share/keys/pkg`, a directory
of the package `minix-pkg` (source: `external/bsd/pkg/etc/keys`). The file
`trusted/minix-cs-daily` has the fingerprint of the daily key. `pkg` checks the signature of the catalogue, and the catalogue
has the checksum of each package. An unsigned repository is not accepted,
except on the USB image and in the harness.

* **Two keys from the start.** The daily key signs each release. The second
  key is not on a computer that has a network, and signs nothing. All systems
  know both. If the daily key is lost or stolen, the second one signs an
  update that removes it.
* **The daily key is on the CI computer, in the account `mxhsign`.** This
  account only signs and publishes, with `mxh publish` of its own checkout
  of `master`. `pkg repo` calls a program to sign (`signing_command`): the
  program gets only the checksum of the catalogue, and gives the signature
  and the public key. The key goes only into the container of `pkg`, which
  has no network, thus the account of the builds never sees the key.
  `mxhsign` publishes only a build that passed the tests.
* **Only `mxhsign` can write to `/mnt/ci/pkg`.** The web server and the
  account of the builds can only read it.
* **The key is made on the CI computer** and never leaves it. A copy is not
  necessary: if the computer breaks, the second key signs the change to a new
  daily key.
* Each person in the local network can start a build in Jenkins, also of a
  branch. This is safe for the key only because Jenkins has no access to it:
  `mxhsign` gets the finished packages of `master` itself.
* Separate accounts protect the key only if the other accounts cannot become
  root. The accounts of Jenkins and of agents are not in the groups `sudo`,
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
does only this. Jenkins runs the jobs. The base system is divided into small
packages. The CI computer serves the packages in the local network.

These choices are open, and belong to the owner of the project. Nothing that
needs an account, a repository, a token or a key starts without a yes.

| No. | Question | Recommendation |
|---|---|---|
| 1 | Does `pkg` replace the plan with sets and `pkgin`, with Debian as a later and separate system? | Yes |
| 2 | Recipes for other software: pkgsrc or FreeBSD ports? | pkgsrc |
| 3 | A second repository for the recipes of other software, `minix-packages`? | Yes, with step 8 |
| 4 | Who has the keys? | The daily key in a separate account of the CI computer, the second key offline with the owner |
| 5 | How often is there a release? | One channel, each night, only if the tests pass. A slower channel when there are other users |

The setup of the CI computer needs root one time.

## Steps

Steps 1 to 5 need no decision except number 1, and no account. Steps 1 and 3
are done, the base has `pkg` (step 2), and the qcow2 and USB images can come
from packages (step 4).

| Step | Work | Test |
|---|---|---|
| 1 | Equal builds: one source path, the date of the commit | Two worktrees with the same commit give the same files |
| 2 | libarchive 3.x, zstd, CA certificates, then `pkg` on Linux and on MINIX-CS | `pkg` installs, updates and removes a test package on a node. The tests of `unzip` and `pkg_add`. The `pkg-install` suite: `pkg` of a node installs all packages on an empty disk |
| 3 | Package rules, `mxh build packages` | Each file is in one package. A system from packages is equal to a system from sets |
| 4 | Images and `minix-install` with packages (done for the qcow2 and the USB image) | The `qcow2-boot` and `install-packages` suites. `pkg check` finds no changed file |
| 5 | `minix-update`, the interface number (done), the kernel in `/boot` (done) | Updates between two builds with the same and with a new interface. A power failure during an update |
| 6 | The stages of the packages in Jenkins, then the web server, the signatures and the releases (`mxh publish`, its test, and the files of the publishing in `harness/ci/publish` are done; the setup on the CI computer waits) | A node updates from the published release. It refuses a changed package and a wrong key (the `pkg-publish` suite). The account of the builds cannot read the key. A build of a different branch does not change the release |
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
  setup runs on a different one, and no computer can download the last
  release.
