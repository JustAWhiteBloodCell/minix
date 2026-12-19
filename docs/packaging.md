# Packages and updates

This document tells how a MINIX-CS computer gets updates. There are two
stages. Stage 1 uses the tools that MINIX-CS has now: the NetBSD sets and
pkgsrc. Stage 2 uses the Debian tools (dpkg and APT), as part of
Debian/MINIX-CS (`roadmap.md`).

## Stage 1: sets and pkgsrc

The build makes the base system as NetBSD sets: `minix-base`,
`minix-comp`, `minix-kernel`, `minix-man`, the X11 sets and others
(`distrib/sets/lists`). Software from outside the base system comes from
pkgsrc as binary packages (`pkg_add`, `pkgin`).

### The update server

An `mxh` command publishes a release to a directory that an HTTP server
gives:

* The sets of the build, as `.tgz` files, and a list of the files with
  their SHA-256 values.
* The kernel and the boot modules.
* A file with the release name: the git commit, the date and the
  architecture.
* The binary packages of pkgsrc for this release, with their summary file
  for `pkgin`.

### The update command

A command `minix-update` on the computer:

1. Gets the release file and compares it with the installed release. If
   the release is the same, it stops.
2. Gets the sets and the kernel, and examines their SHA-256 values.
3. Copies the kernel and the boot modules of the installed release to a
   fallback directory, and adds a boot menu entry for them.
4. Extracts the sets over `/`, but not the `etc` sets.
5. Merges the files of the `etc` sets with `etcupdate`: a file that the
   user did not change is replaced; a file that the user changed is
   merged, and the command shows the conflicts.
6. Runs `postinstall` to remove the files that the new release does not
   have.
7. Runs `pkgin upgrade` for the packages of pkgsrc.
8. Tells the user to restart the computer.

If the new kernel does not start, the user selects the fallback entry in
the boot menu.

### Limits of stage 1

* A set replaces all of its files. There is no update of one program
  only.
* The sets have no dependencies. The packages of pkgsrc have
  dependencies, but not on the sets.
* The update writes over the running system. A failure during the
  extraction can leave a mix of two releases. The fallback kernel does
  not remove this risk, because the files of `/usr` are not kept.

## Stage 2: Debian packages

Debian/MINIX-CS uses dpkg and APT. Each part of the base system is a
Debian package: the kernel, each server and driver, the C library and the
commands. Then `apt upgrade` updates one package or all packages, with
dependencies and with the rules of Debian for the configuration files.

Stage 2 needs:

* An architecture name for dpkg (`minix-amd64`) in `dpkg-dev`.
* A C library and a toolchain that Debian can use (`roadmap.md`).
* The base system in Debian source packages, with `debian/` directories,
  so that the Debian tools build it.
* An APT archive with the packages, signed with a key of the project.

dpkg and APT can run on the userland of stage 1 before the port of
Debian is complete. But until the base system is in Debian packages,
dpkg only adds dependencies and configuration files to the files that the
sets give. Thus stage 2 starts with the port of the C library, not
before.

## Order of the work

1. Stage 1: the `mxh` command that publishes a release, and
   `minix-update`. This gives the ThinkPad T480 and other real computers
   an update path.
2. Stage 2: with the C library and the toolchain for Debian.
