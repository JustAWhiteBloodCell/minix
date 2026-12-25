# MINIX development harness (mxh)

The harness builds MINIX, runs MINIX in QEMU virtual machines ("nodes"), and
tests and benchmarks MINIX. The harness is the base for all other work on
this MINIX spin.

This document uses ASD-STE100 Simplified Technical English.

## 1. Requirements

The host must have these items:

- Linux on x86-64, with KVM (`/dev/kvm`). Without KVM, QEMU uses TCG, which
  is approximately 10 times slower.
- Python 3.10 or later. The harness uses only the standard library.
- QEMU: `qemu-system-i386` and `qemu-img`.
- Podman. The build runs in a container, so the host needs no compiler.
- For FUSE mounts: `fusermount3` (package `fuse3`).
- For shared directories: `virtiofsd` (package `virtiofsd`).

You do not need root access for any harness command.

## 2. Quick start

Do these steps from the root of the source tree:

1. Build MINIX and the disk image. The first build on a computer takes
   approximately 30 to 60 minutes. Later builds are incremental, and the first
   build of a new worktree uses the build cache (see section 4).

   ```
   harness/bin/mxh build
   ```

2. Start a node. The harness waits until the node is ready.

   ```
   harness/bin/mxh up
   ```

3. Run a command on the node.

   ```
   harness/bin/mxh exec node1 -- uname -a
   ```

4. Run the smoke tests.

   ```
   harness/bin/mxh test node1
   ```

5. Stop the node.

   ```
   harness/bin/mxh down
   ```

To make the command shorter, add `harness/bin` to `PATH`.

## 3. Commands

Run `mxh COMMAND --help` for all options of a command.

| Command | Function |
|---|---|
| `build` | Build MINIX and the disk image in the build container. |
| `build --x11` | Also build X11 and put the X sets in the disk image. |
| `build --no-zfs` | Leave out ZFS: the programs and the service, for a faster build. Sets `MKZFS=no`. |
| `build --smp` | Build the kernel and the servers for SMP. See "SMP" in section 4. |
| `build list` | Show the build snapshots. |
| `build shell` | Open a shell in the build container. |
| `publish --to DIR --key KEY` | Publish the packages as a signed release. See "Packages" in section 4. |
| `up [NODE...] [-n N]` | Create and start nodes. |
| `up NODE --share DIR` | Start a node with a host directory on `/mnt/host` (virtiofs). |
| `up NODE --memory MB` | Start a node with MB of memory. The node keeps this size. |
| `up NODE --cpus N` | Start a node with N CPUs. The node keeps this number. |
| `up NODE --ktrace CLASSES` | Start a node with the kernel event trace. The node keeps this setting. See section 9. |
| `down [NODE...] [-a]` | Stop nodes. |
| `restart [NODE...]` | Stop and start nodes. |
| `destroy [NODE...] [-a]` | Stop nodes and delete their disks. |
| `status` | Show the nodes. |
| `console [NODE]` | Connect to the system console. Type Ctrl-] to disconnect. |
| `screenshot [NODE] [FILE] [--fb]` | Write the VGA screen (or with `--fb`, the `/dev/fb0` screen) to a PNG file. |
| `exec NODE -- CMD` | Run a shell command. The exit status of `mxh` is the exit status of the command. |
| `push NODE SRC... DEST` | Copy host files to a guest directory. |
| `pull NODE SRC... DEST` | Copy guest files to a host directory. |
| `ssh NODE` | Connect with SSH. The guest must run `sshd`. |
| `test [NODE] --suite S` | Run a test suite. See section 8. |
| `check [--suites S,S] [--build B] [--cpus N]` | Run suites in parallel, each on a new node, and show the results. See "Parallel checks" in section 8. |
| `capture [NODE]` | Stop a node and save its memory, registers, machine state and disks. See section 9. |
| `inspect [CAPTURE] [PROCESS]` | Show the processes of a capture, or examine a process with GDB. |
| `inspect --timeline [CAPTURE]` | Show the kernel event trace of a capture. See section 9. |
| `revive [CAPTURE]` | Start a stopped machine from a capture, with a GDB server. |
| `core FILE` | Open GDB on a core file of a MINIX process. See section 9. |
| `bench` | Run the benchmarks. |
| `bench list`, `bench compare A B` | Show and compare benchmark results. |
| `fs ls/cat/get TARGET PATH` | Read the MINIX file system of a node disk or an image. |
| `mount TARGET DIR` | Mount a MINIX file system with FUSE (read-only). |
| `umount DIR` | Unmount a FUSE mount. |

The node names are `node1` to `node16`. You can also use the numbers `1`
to `16`. If you do not give a node, the harness uses `node1`. Use `node1`
to `node3` for your work: `mxh check` uses the nodes from `node4`.

## 4. Builds

`mxh build` runs `releasetools/x86_hdimage.sh` in a Podman container. The
container uses Ubuntu 18.04, because the LLVM and binutils versions in the
source tree do not compile with current host compilers. The file
`harness/build/Containerfile` sets up the container. When this file
changes, the harness makes a new container automatically.

The build writes its objects to `.mxh/obj.i386`. When the build is
complete, the harness copies the result to a build snapshot:

```
.mxh/builds/<date>-<time>-<git revision>/
    disk.img        hard disk image (MBR, partitions root, usr and home)
    kernel, mod*    kernel and boot modules
    manifest.json   git revision and time of the build
```

`.mxh/builds/latest` points to the last snapshot. A node uses the snapshot
that was the latest when you created the node. Thus a new build does not
change a node that exists. To use a new build on a node, use
`mxh up --fresh NODE`. This deletes the disk of the node.

To use a different state directory, set `MXH_STATE`. To set the number of
build jobs, set `MXH_JOBS`.

### The build cache

All worktrees of the repository share one build cache: `.mxh/cache` of the
main checkout. To use a different directory, set `MXH_CACHE`. The cache
has three parts:

- `tools`: the build tools (the Clang cross compiler, nbmake, the image
  tools). The harness builds them one time for each version of their
  sources, and gives each object directory a copy (`tooldir`). If two builds
  need the same tools at the same time, one build makes them and the other
  build waits. The log is `.mxh/tools-<arch>.log`.
- `ccache`: the compiler cache. The first build of a new worktree gets
  from it the objects that a different worktree compiled. It takes
  approximately 5 minutes (16 jobs), or 10 minutes if the sources of the
  tools are different.
- `distfiles`: the source archives that the `fetch.sh` scripts download.

The cache does not give old results:

- The key of the tools is a hash of the build container and of the contents of
  their source files, also of changes that are not committed. The list of these
  files is `harness/build/tool-sources.txt`. The harness builds the tools
  from a copy of the files in the list. If a tool needs a file that is not
  in the list, its build fails: add the file to the list.
- When the programs of the tools change, the harness deletes the objects in
  the object directory. The build then compiles all files with the new tools.
- The key of the compiler cache is the source file, all headers that it
  includes, the options and the compiler. When a header changes, the files
  that use it compile again.

An object directory with tools that its own build made (from a build
before the cache) keeps them. To use the tools of the cache, delete the
object directory.

It is safe to delete `.mxh/cache` when no build runs. The next build makes
it again. The compiler cache deletes its oldest files when it is larger
than 30 GB.

The debug information gives `/usr/src` as the path of the source tree. For
your own GDB commands, use `set substitute-path /usr/src <checkout>`.

### Builds of only the kernel and the services

After a complete build, `mxh build` looks at the files that changed. It
builds only `minix/kernel`, `minix/fs`, `minix/net`, `minix/servers` and
`minix/drivers`, and makes the sets and the image, if these conditions are
true:

- Each changed file is a C or assembler file of these directories.
- The rest of the system does not use the file. Some headers of the kernel
  are in use in `libsys` and `trace`, for example `minix/kernel/proc.h`.
  The harness gets the list from the dependency files of the compiler.
- The options and the build tools are those of the last complete build.

For all other changes, the build goes through all directories, and the
harness shows the reason. The harness does not see changes of a file that
git ignores, if the file is not in git: use `--full` for such a change. Make still compiles only the files that depend on
the change. To go through all directories in each case, use
`mxh build --full`. The rules are in `harness/mxh/services.py`.

### Builds from published packages

The first build in a new worktree is a complete build. With `--prebuilt`,
`mxh build` uses the packages that the CI computer publishes
(`http://10.2.0.80:8081`, see "Published packages"), or the releases at the
URL or in the directory after the option. It takes the newest release whose
commit is in the history of the worktree and whose build had the same
options. If only C or assembler files of the kernel and the services changed
after that commit, it installs the packages as the destination directory,
builds the kernel and the services, and makes the image (approximately 2
minutes). For all other changes, and if the build tools are not in the build
cache, it makes a complete build. Example:

```
harness/bin/mxh build --arch amd64 --smp --x11 --prebuilt
```

The rules are in `harness/mxh/prebuilt.py` and `docs/packaging.md`
("Faster builds"). The `packages` suite checks the selection of the release
and the rules.

### Builds in more than one worktree

Each build uses all CPUs. Thus the builds of all worktrees take turns: `mxh
build` waits until the builds that started earlier are complete, and shows
which build it waits for. The order is the order of the start. A build
that was killed does not stop the others. Set `MXH_NO_WAIT=1` to start at
once.

A build runs with a lower CPU priority (`nice`) than the nodes.

### amd64

`mxh build --arch amd64` builds the amd64 port in `.mxh/obj.amd64` and
makes a snapshot with the name suffix `-amd64`. `.mxh/builds/latest-amd64`
points to the last amd64 snapshot. The snapshot also holds `kernel32`, the
kernel as an ELF32 file with physical addresses: QEMU boots this file with
the multiboot loader. The amd64 disk image has no boot blocks and no boot
monitor, because they are i386 code.

To start an amd64 node, give the snapshot:

```
mxh up --build latest-amd64 node2
```

### SMP

`mxh build --smp` builds the kernel and the servers with `CONFIG_SMP` for 8
CPUs or less. The build uses a separate object directory,
`.mxh/obj.i386-smp`, and makes a snapshot with the name suffix `-smp`.
`.mxh/builds/latest-smp` points to the last SMP snapshot. A node of an SMP
snapshot has 2 CPUs, if you do not give `--cpus`:

```
mxh up --build latest-smp node3
mxh up --build latest-smp --cpus 4 node3
```

All CPUs share one big kernel lock: only one CPU at a time runs kernel code.

### X11

`mxh build --x11` also builds X11, on i386 and on amd64 (for example
`mxh build --arch amd64 --smp --x11`). The X11 sources are not in this
repository. The first X11 build clones the `xsrc` repository of MINIX
(branch 3.4.0) to `.mxh/xsrc`. The X11 programs install in `/usr/X11R7`.
The first X11 build takes approximately 7 minutes more than a usual build
(16 jobs).

To start X on a node, run `startx` in the guest. There is no
`xorg.conf`: Xorg finds the VMware SVGA device (section 5) and the
keyboard and mouse (`/dev/kbdmux0`, `/dev/sysmouse`) automatically. The
screen size is 800x600. Use `mxh up --gui` or `mxh screenshot` to see the
screen. While Xorg runs, it is the only reader of the input devices, thus
the input checks of the smoke suite show SKIP.

Some Xorg drivers (for example `vmware`) take the address of a function in
the server module `vgahw`. The dynamic linker must resolve this address
when the server loads the driver, before the driver loads `vgahw`. Thus
the build records `vgahw` as a dependency of these drivers (variable
`DRIVER_SUBMODULES` in
`external/mit/xorg/server/drivers/Makefile.xf86-driver`).

For an X server without a screen, use `Xvfb :1 &` and `DISPLAY=:1`.

### CMake projects

The build container has CMake 3.27 and Ninja. The toolchain file
`minix/cmake/minix-amd64.cmake` cross-builds a CMake project for MINIX-CS
on amd64. It uses the cross tools and the sysroot (`destdir.amd64`) of an
amd64 build; give the object directory with `MINIX_OBJDIR`:

    podman run --rm -v $PWD:$PWD -w $PWD localhost/mxh-build:<tag> \
        cmake -G Ninja -S <source> -B <build> \
        -DCMAKE_TOOLCHAIN_FILE=$PWD/minix/cmake/minix-amd64.cmake \
        -DMINIX_OBJDIR=$PWD/.mxh/obj.amd64-smp

`CMAKE_SYSTEM_NAME` is `Minix`. The platform file
`minix/cmake/Platform/Minix.cmake` uses the rules of NetBSD. CMake finds
libraries, headers and packages only in the sysroot. The `cmake` suite
builds `harness/guest/cmake` in this way and runs its programs on the node.

### Ports

`mxh build ports --arch amd64 --smp` cross-builds the ports in
`minix/ports`: packages that build with meson or autoconf, for example
libdrm, the X server and Mesa (`docs/xorg-update.md`). Each port is a
directory with `port.toml` (version, source archive and its SHA-256, build
system, dependencies, options) and a `patches` directory. An optional
`files` directory has files that the build copies below the prefix, with
the same relative path (for example the default configuration of the X
server, `files/etc/X11/xorg.conf`).

* The ports build in their own container (`harness/build/ports`), because
  meson and Mesa need Python 3.9 or later. The libtool of the container
  knows MINIX-CS (`libtool-minix.patch`), and each autotools port runs
  `autoreconf`, so that it builds shared libraries.
* They use the cross tools and a copy of the destdir of the last amd64 SMP
  build with X11 (`mxh build --arch amd64 --smp --x11`) as the sysroot
  (`.mxh/ports/sysroot`). Each port goes into the
  sysroot for the ports that depend on it. The meson cross file is
  `.mxh/ports/cross-amd64.ini`.
* The prefix is `/usr/X11R7`. The result is in `.mxh/ports/stage` and
  `.mxh/ports/ports.tgz`. The `xorg` suite installs it on a node; to
  install it yourself, push the archive and extract it in `/`.
* `--port NAME` builds only that port and its dependencies. A port
  builds again when its `port.toml`, its patches, its files, the build commands, the
  cross file or the container change. The logs are
  in `.mxh/ports/logs`.

### USB images

`mxh build usb --arch amd64 --smp` makes an image for a USB stick from the
last build: `.mxh/usb/minix-cs-amd64-smp.img`. Use it to start MINIX-CS on
a real computer:

* The root file system (the sets `minix-base` and `minix-comp`) is in the
  RAM disk of the memory driver (boot option `bootramdisk=1`). The system
  does not need a driver for the USB stick. Changes are lost at shutdown.
* The boot option `disks=no` starts no disk driver. The system does not
  read or write the disks of the computer.
* GRUB starts the kernel. The image is a hybrid ISO image with an EFI system
  partition: a computer starts it from a USB stick or from a CD, with a BIOS
  (or legacy boot, CSM) or with UEFI. Disable Secure Boot.
* With UEFI, the text console is on the frame buffer that GRUB selects. The
  kernel writes the messages of a panic there also. If the serial console
  has the kernel messages (`cttyline=0`), they go only to the serial port.
* The GRUB menu has these entries: all CPUs with the APIC (the default),
  one CPU with the APIC, one CPU with the 8259 PIC, and a serial console.
* `--sets "SETS"` gives the sets of the root file system, for example
  `--sets minix-base`. GRUB loads the RAM disk below 4 GB in one piece.
  On some computers a large RAM disk does not fit: GRUB writes
  "error: out of memory" and the kernel stops with "expecting 12 boot
  processes/modules, found 11". Then make the image with fewer sets.
* `--overlay DIR` copies the files of `DIR` into the root file system,
  with their modes and the owner root. Use it for files that must not go
  into the repository, for example SSH host keys and
  `root/.ssh/authorized_keys`. Keep `DIR` outside the checkout.

The command needs the GRUB modules for BIOS (package `grub-pc-bin`) and for
UEFI (package `grub-efi-amd64-bin`). The packages do not need to be
installed. Unpack them into the state directory:

    apt-get download grub-pc-bin grub-efi-amd64-bin
    dpkg-deb -x grub-pc-bin_*.deb .mxh/grub/root
    dpkg-deb -x grub-efi-amd64-bin_*.deb .mxh/grub/root

Or set `MXH_GRUB_PC_DIR` and `MXH_GRUB_EFI_DIR` to directories with the
modules. The host must
have `grub-mkrescue` and `xorriso`. Write the image to a stick with
`dd if=.mxh/usb/minix-cs-amd64-smp.img of=/dev/sdX bs=4M conv=fsync`.
Examine the device name with `lsblk` first.

The `usb-boot` suite makes the image and starts it in QEMU with a BIOS and
with UEFI (package `ovmf`).

#### Installation on a disk

`minix-install` copies the system of the USB image, or of the network
boot, to a disk of the computer. The computer then starts from the disk,
and changes stay. The program erases the disk.

1. Start the computer from the USB image, and log in as root.
2. Type `minix-install`. The program starts the disk drivers and shows the
   disks. Select a disk, and type its name again to continue.
3. Answer the questions (host name, time zone, keyboard, password of
   root).
4. Remove the USB stick and type `shutdown -r now`.

The RAM disk of some computers cannot hold the compiler (one computer
loads a RAM disk of 806 MB, but not of 908 MB). Make the image with
`--sets minix-base` for them. The USB image and `.mxh/netboot` have the
other sets in the directory `sets`, and `minix-install` adds the compiler
(`minix-comp`) and X11 (`x11`) to the disk from there. X11 is there only if
you make the build and the image with `--x11`. To install without X11,
answer `minix-comp` or `none` to the question about the sets. On the
installed system, `startx` starts X11.

`minix-install -n DISK` shows the partitions and writes nothing. The
manual page `minix-install(8)` gives the options and the partitions. The
image does not have the agent of the harness. Files of `--overlay` (for
example SSH keys) go to the disk also.

The `install` suite installs the system on virtual IDE, SATA, NVMe and
virtio disks, and starts it from them. If the last build was made with
`--x11`, the suite also starts X11 on the installed systems.

### Images from packages

With `--from-packages`, `mxh build usb`, `mxh build netboot` and
`mxh build qcow2 --image-only` take the files of the image from the packages of the last build (run
`mxh build packages` first), in place of the sets. `pkg -r` installs the
packages into an empty directory, and the image gets the files, the database
of `pkg` and the owners and modes that `pkg` gave the files. `pkg` on the
system then knows all its packages, and can update them.

* The qcow2 image has all packages.
* The USB image has the repository in the directory `packages`; the
  network boot files have it in `packages` of the web server, and the boot
  option `packages=` gives its address. `minix-install` adds the packages of
  the sets from it with `pkg`, also over HTTP.
* An image with an X11 set also gets the packages of all ports (run
  `mxh build packages --with-ports`). Their files replace the files of the
  base X packages.
* The USB image has the packages that have the files of its sets, and the
  directory `packages` in place of `sets`: a copy of the repository and the
  file `SETS`, which gives the packages of each set. `minix-install` then
  asks the same questions, and adds the packages of the selected sets with
  `pkg`. The installed system has the database.
* The `qcow2-boot` suite runs `pkg check` on an image from packages. The
  `install-packages` suite installs a USB image from packages.
* The package `minix-kernel` has the boot files in `/boot/minix/.temp`. An
  installed system has them on the `/boot` partition, thus `pkg check` shows
  them as missing.
* `minix-update` updates a system from packages from the repository in
  `/etc/pkg/MINIX-CS.conf`, and copies a new kernel to the directory of GRUB.
  For a repository with a new interface number, it downloads the packages,
  and `/etc/rc` installs them at the next start. The `update` suite tests
  it.
* `pkg` cannot make entries of `/dev`: devfs makes them. The packages do not
  have the directories below `/dev` (the rule `ignore` in
  `distrib/packages/base.rules`), and the image takes them from the sets.

### Writable disk images

`mxh build qcow2 --arch amd64 --smp` builds MINIX (as `mxh build`) and
makes a disk image with GRUB: `.mxh/qcow2/minix-cs-amd64-smp.qcow2`. With
`--image-only`, it makes the image from the last build. The command does
not make a build snapshot for the nodes. The system is on the
disk, and changes stay. Use it in QEMU, libvirt or other hypervisors, with a
BIOS or with UEFI:

```
qemu-system-x86_64 -accel kvm -m 2048 -smp 2 -drive file=minix-cs-amd64-smp.qcow2
virt-install --name minix-cs --memory 2048 --vcpus 2 --osinfo generic \
    --disk minix-cs-amd64-smp.qcow2,bus=virtio --import
```

For UEFI, add `-bios /usr/share/ovmf/OVMF.fd` to the command of QEMU, or
`--boot uefi` to `virt-install`. Disable Secure Boot.

* The disk is 13 GB: root 1 GB, `/usr` 8 GB, `/home` 4 GB (UFS2), and an EFI
  system partition of 256 MB (slot 4). Slots 1 to 3 have the same MINIX
  names as the disk of the nodes (`c0d0p0` to `c0d0p2`).
* GRUB reads the root file system. The menu is `/boot/grub/grub.cfg`. The
  kernel and the boot modules are in `/boot/minix_default`: to try a new
  kernel, copy its `kernel32` there and restart.
* The image has all sets of the disk image of the nodes. With `--x11` it
  also has the X11 sets. `--sets` gives other sets.
* The image does not have the files of the harness: no agent, and no
  `rc.local` of the harness. Log in as root on the console; root has no
  password.
* GRUB shows its menu on the screen and on the first serial port. The
  entries are: all CPUs with the APIC (the default), one CPU, the 8259 PIC,
  the serial console, and single user.
* The system finds an IDE, SATA (AHCI), virtio or NVMe disk itself.
* The image can also go on a USB stick (`qemu-img convert -O raw`, then
  `dd`). Each image has a random disk signature in its MBR, and the GRUB
  entries give it in the boot option `rootdisksig`. The boot RAM disk
  mounts the root file system from the disk with that signature, also on a
  computer with an internal disk. If no IDE, SATA, virtio or NVMe disk has
  the signature, the RAM disk starts `usb_storage` for the USB disks (see
  `rootprobe(8)`). If the root partition has no MINIX file system, the RAM
  disk shows the disks and their partitions, then stops.
* The `qcow2-boot` suite boots the image from an IDE disk, writes a file,
  and boots it again from a virtio disk and a SATA disk, with UEFI from
  a virtio disk and an NVMe disk, and from a USB stick on a computer whose
  SATA disk has ext4.

### Packages

`mxh build packages` makes packages for `pkg`, the package manager of
FreeBSD, from the last build of the checkout:

```
harness/bin/mxh build --arch amd64 --smp --x11
harness/bin/mxh build packages --arch amd64 --smp
```

* The packages and the catalogue go to `.mxh/packages/minix-amd64-smp`. This
  directory is a repository without a signature.
* `distrib/packages/base.rules` gives each file of the base system its
  package. If you add a file to the system that no rule knows, the command
  stops and shows the file: add a rule.
* A package that has the same files as the one in the repository keeps its
  version. The command replaces only the packages that changed, and shows
  them.
* The version is the date of the commit. A second package from the same commit,
  for example with changes that are not committed, gets a number after it.
* The kernel package provides the interface number of
  `distrib/packages/interface`, and the packages of the services, the
  libraries and the commands need it. If you change the message headers
  (`minix/include/minix/{callnr,com,ipc,ipcconst,vfsif}.h`), the command
  stops. Then run it with `--interface new` if the format of a message
  changed, or `--interface same` if you only added messages, and commit the
  file with the headers.
* With `--with-ports`, the command also makes a package of each port that
  `mxh build ports` built (see "Ports"). The name of the package is the name
  of the port, its origin is `ports/NAME`, and its version is the version of
  the software, then the date of the commit. Its dependencies are the
  `depends` of `port.toml`. The files of the ports replace the files of the
  sets with the same path (for example the X server 26.1 replaces the X
  server of the X11 sets): the base packages do not have them.
* With `--with-freebsd`, the command also makes the package
  `freebsd-runtime` (origin `compat/freebsd-runtime`): the FreeBSD files of
  `/compat/freebsd` (the list `RUNTIME` of `harness/mxh/freebsd.py`, not
  changed), the link `/compat/freebsd` to `/usr/compat/freebsd`, the
  configuration of FreeBSD `pkg`, and the command `freebsd-pkg`. After the
  installation, the package copies the users and groups of MINIX-CS to
  `/compat/freebsd/etc` and makes the hints file of `ld-elf.so.1`.
  `freebsd-pkg` takes the arguments of `pkg(8)`, for example
  `freebsd-pkg install jq`: it gets FreeBSD `pkg` from `pkg.FreeBSD.org` at
  the first call, and installs FreeBSD packages in `/compat/freebsd`. The
  `freebsd-runtime` suite tests the package on a node.
* `pkg` runs in a container (`harness/pkg`). The first use builds it.
* The base of MINIX-CS has the same version of `pkg` (`external/bsd/pkg`), with
  the same patch (`harness/pkg/minix-cs.patch`). `docs/packaging.md` is the
  design.

`mxh publish` puts the packages in a directory that a web server gives to the
network, as a signed release (`docs/packaging.md`, "Hosting"):

```
harness/bin/mxh publish --make-key /path/keys/daily.key
harness/bin/mxh publish --to /mnt/ci/pkg --key /path/keys/daily.key
```

* `--make-key` makes an RSA key and its public key (`.pub`), and shows the
  text of the file that makes `pkg` trust the key. Put that file in
  `/usr/share/keys/pkg/trusted` of the systems.
* Each release is a directory `DIR/amd64/RELEASE` with all packages. The name
  of the release is the UTC time, or `--release NAME`. A package that is equal
  to the one in the release before it is a hard link to that file.
* `DIR/amd64/latest` points to the new release after all its files are
  there. The newest 14 releases stay (`--keep N`).
* The key signs the catalogue in the container of `pkg`, which has no
  network. The systems trust the fingerprint of the key
  (`signature_type: "fingerprints"`).
* `--from DIR` publishes the packages of a different directory, for example
  the packages that a CI job made.

### Images to keep

`mxh share` makes images for people from the last build of the
checkout. Build with `mxh build --arch amd64 --smp` first (with `--x11`
for X11), then:

```
harness/bin/mxh share           # both images; "mxh share qcow2" makes one
```

* The images go to `minix-images` beside the main checkout, or to
  `MXH_IMAGES`. A name has the date and the commit, for example
  `minix-cs-amd64-smp-x11-20261222-c6981a45d.qcow2` and
  `minix-cs-amd64-smp-x11-20261222-c6981a45d-usb.img`. Without X11, the name
  does not have `-x11`. No image replaces a different image, because
  the changes of its user are in the file. Delete old images yourself.
* If `mxh build packages --arch amd64 --smp` made the packages of the same
  build, the images come from the packages (`--from-packages`): `pkg` knows
  all files, and `minix-update` updates the system from the repository of
  MINIX-CS. Otherwise the images come from the sets, and the command tells
  that `minix-update` cannot update them.
* Then the command boots each image in QEMU, logs in, and starts X if the
  image has it. For an image from packages, `pkg` must know its packages
  and the repository. The test does not change the image.
* The links `minix-cs-amd64-smp-x11.qcow2` and
  `minix-cs-amd64-smp-x11-usb.img` (and the same names without `-x11`) give
  the latest good image. A link moves only if the image passed the test and
  its commit is on `origin/master`, without uncommitted changes.
* QEMU opens the file that the link gives at its start. A link that moves
  does not change a system that runs. The new image does not have the files
  that you made in the old image.

### Real computers with a JetKVM

A JetKVM is a network KVM. It gives the screen of a computer (HDMI) in a
web browser, a USB keyboard and mouse, and virtual media: it shows an
image file to the computer as a USB disk or a USB CD. Thus a computer can
start the USB image without a USB stick and without a person at the
computer. The address and the password of the JetKVM are local to the
network of the user. They are not in the repository.

Do these steps:

1. Make the image: `mxh build --arch amd64 --smp`, then
   `mxh build usb --arch amd64 --smp`. The image is
   `.mxh/usb/minix-cs-amd64-smp.img`.
2. Connect the JetKVM to the computer: the HDMI cable to the HDMI output
   of the computer, and the USB cable to a USB port of the computer.
3. In the web page of the JetKVM, open "Virtual Media", select
   "JetKVM Storage Mount" and put the image in the storage of the
   JetKVM: "Upload a new image", or "Download from URL" with a URL from
   a web server on the host (for example `python3 -m http.server` in
   `.mxh/usb`). Give each image a different name. Mount the image as a
   disk. The image is a hybrid ISO image, thus the CD mode also works.
   Do not use "URL Mount": the JetKVM then reads the image from the
   host during the boot, which is slow, and it needs a web server with
   HTTP range requests. A boot from a URL mount stopped once with
   "expecting 12 boot processes/modules, found 5".
4. Set the firmware of the computer (on an Intel NUC, push F2 at power
   on): Secure Boot off. The image starts with legacy (CSM) boot and with
   UEFI.
5. Start the computer and open the boot menu (on an Intel NUC, push F10
   at power on). Select the USB device of the JetKVM.
6. In the GRUB menu, select an entry. Start with the default entry (all
   CPUs). If the system stops, try the entry with one CPU, then the entry
   with the 8259 PIC. The serial console entry needs a serial connection
   to the computer.
7. Record the result: a screenshot of the screen in the JetKVM page, the
   GRUB entry, and the last messages before a stop or a panic.

The system does not use the disks of the computer (`disks=no`), and the
root file system is in RAM. Thus a test does not change the computer.
If the computer stops, a power switch on the network can turn it off and
on. The JetKVM keyboard can then select a different GRUB entry.

The JetKVM is a USB keyboard and a USB pointer with absolute positions.
After GRUB, the `xhci` driver gives their events to the system (the BIOS
gives the keyboard to GRUB). The driver does not support external USB
hubs: connect the JetKVM to a port of the computer. Many computers have
no PS/2 keyboard controller: then `pckbd` writes "Controller self-test
failed", and this is correct.

#### Network boot

A new image in the JetKVM storage takes much time: the image is
approximately 600 MB. The network boot gets each new build from the
host. The computer starts a small iPXE loader once from the JetKVM, and
at each start the loader gets the boot files from a web server on the
host. The computer must have an Ethernet connection to the network of
the host, with a DHCP server.

The boot has two stages. iPXE gets an address with DHCP and runs the
boot script `boot.ipxe`. With a BIOS, the script starts GRUB
(`grub.pxe`), which uses the network of iPXE. With UEFI, iPXE gives the image
`netboot.img` to the firmware as a disk (HTTP SAN boot), and reads its
blocks with HTTP range requests. GRUB for UEFI starts from the EFI system
partition of the image. GRUB shows the menu of the
USB image and loads the kernel and the boot modules over HTTP. iPXE alone cannot load a large
RAM disk on some computers ("Requested memory not available"): it keeps
a copy of each file below 4 GB and then copies it to its multiboot
address, thus it needs two times the size of the RAM disk below 4 GB.
GRUB reads each file directly to its address.

1. Clone iPXE into the state directory (one time):
   `git clone --depth 1 https://github.com/ipxe/ipxe.git .mxh/ipxe`.
2. Make the files: `mxh build --arch amd64 --smp`, then
   `mxh build netboot --arch amd64 --smp --url http://HOST:8770/`. HOST
   is the address of the host on the network of the computer. The files
   go to `.mxh/netboot`: the kernel, the boot modules, `grub.cfg`,
   `grub.pxe`, `netboot.img`, `boot.ipxe`, the loader for a BIOS `ipxe.usb`
   and the loader for UEFI `ipxe-efi.img` (a disk with an EFI system
   partition). The loaders and GRUB have the address of the server in
   them.
3. Start a web server on the host: `python3 harness/mxh/httpserve.py
   8770 .mxh/netboot`. The boot with UEFI needs byte ranges, which
   `python3 -m http.server` does not give. The firewall of the host must let the computer connect
   to the port.
4. Put `ipxe.usb` (BIOS) or `ipxe-efi.img` (UEFI) in the JetKVM storage
   and mount it as a disk (step 3 above). `ipxe.usb` is approximately
   500 KB, `ipxe-efi.img` 65 MB. Make them again only when the URL
   changes.
5. Start the computer from the USB device of the JetKVM (steps 4 and 5
   above). If the web server does not answer, iPXE tries again every 5
   seconds.

For each new build, do step 2 again, then restart the computer. The
loader stays in the JetKVM. The RAM disk is the largest file
(approximately 900 MB with the default sets). GRUB loads it more slowly than iPXE: in QEMU it
took approximately 2 minutes. With a BIOS, iPXE needs a driver for the
network card of the computer: iPXE has drivers for most Intel and
Realtek cards. With UEFI, iPXE uses the network driver of the firmware. Disable Secure Boot: iPXE and GRUB are not signed. The
`netboot-boot` suite boots the files in QEMU with a BIOS and with UEFI.

The iPXE menu also has a shell. To start the build of a different
checkout with the same loader, start a web server for its files on a
different port, select the shell, and type
`chain http://HOST:PORT/boot.ipxe`.

#### Tests on a real computer over the network

Some computers cannot load a RAM disk of approximately 900 MB (the
default sets): GRUB stops the download of `mod06_memory` at once, and
the system does not start. Then use `--sets minix-base` (approximately
680 MB). That set has no C compiler. Thus `harness/netboot/hwkit.sh`
compiles the test programs on the host into an overlay, and
`harness/netboot/hwtest.py` runs them over SSH, and also a check of UFS
that writes only to the RAM disk `/dev/md0`. Keep the key and the
overlay outside the checkout. Do these steps one time (OVERLAY and KEY
are paths of your choice):

    mkdir -p OVERLAY/root/.ssh
    ssh-keygen -t ed25519 -N '' -f KEY
    cp KEY.pub OVERLAY/root/.ssh/authorized_keys
    chmod 700 OVERLAY/root/.ssh

For each build:

    harness/bin/mxh build --arch amd64 --smp
    harness/netboot/hwkit.sh OVERLAY
    harness/bin/mxh build netboot --arch amd64 --smp --sets minix-base \
        --overlay OVERLAY --url http://HOST:8770/
    python3 harness/mxh/httpserve.py 8770 .mxh/netboot

Then restart the computer. With a network power switch, turn the power
off, wait 10 seconds, and turn it on (set the firmware of the computer
to start when it gets power). After approximately 3.5 minutes (2
minutes are the download of the RAM disk), the computer answers SSH.
Find its address in the log of the web server (the address that got the
files), or with `ip neigh` on the host. Then run:

    harness/netboot/hwtest.py ADDRESS KEY

The script writes a line for each failed regression check, the totals,
and the time of `getpid`, `lseek`, `fstat` and `stat` (`vfsbench`) for 1, 4 and
8 processes. To start with a different boot option, for example
`ipc_fast=1`, add it to the first `multiboot` line of
`.mxh/netboot/grub.cfg` and restart the computer. These checks fail on a
real computer for reasons of the test set-up: `devfs_newdisk` (no
`vnconfig` in `minix-base`), `kint_window` (no disk, `disks=no`),
`resolver` (no DNS server on the network of the test), and
`locale_utf8` (it needs a dynamic program). `aio`, `c11_libc` and
`phdrs` fail as static programs, also in QEMU.

`harness/netboot/hwloop.sh` does all of these steps with one command:
the build, the files, the web server, the power cycle, the wait for SSH
and the tests. It reads the settings of the network (the URL, the MAC
address of the computer, the commands of the power switch, the key and
the overlay) from the environment or from `~/.config/mxh/hw.env`. The
comment at the top of the script gives the variables. With `--x11` the
RAM disk also has X (the sets `xbase`, `xetc` and `xserver`, and the
fonts of `fonts/misc`); then `startx` on the console of the computer
starts X. `--sets` gives the sets of the RAM disk: with
`--x11 --sets minix-base`, `minix-install -s x11` gets X from the web
server. `--no-test` stops when the computer answers SSH.

To try the network boot in QEMU, start QEMU with `ipxe.usb` as a disk,
an e1000 network card and 3 GB of memory. In the user network of QEMU,
the address of the host on its network works. To try a computer with
little memory below 4 GB, give QEMU `-machine pc,max-ram-below-4g=1G`
and more memory (for example `-m 6G`).

## 5. Nodes

A node is one QEMU process. The harness starts QEMU directly, without
libvirt (see section 12). Each node has these parts:

| Part | Guest device | Function |
|---|---|---|
| `disk.qcow2` | `vtbd0`, `/dev/minix/c0d0` (virtio-blk) | System disk. It is a copy-on-write layer on `disk.img` of the build. |
| `xfer.img` | `vtbd1`, `/dev/minix/c1d0` (virtio-blk) | Transfer disk for `push` and `pull` (512 MiB). |
| Serial port 1 | `ttyu0` | System console, with a login prompt. |
| Serial port 2 | `ttyu1` | Agent: a root shell for harness commands. |
| Network card 1 | e1000 (`em0`) | QEMU user network. Host port to guest port 22. At boot time, dhcpcd gets the address 10.0.2.15 from QEMU. |
| Network card 2 | e1000 (`em1`) | Private network between the nodes (multicast socket). It has no DHCP server: dhcpcd gives it a link-local address (169.254.0.0/16). |
| Shared directory (optional) | `vhost-user-fs-pci` | Host directory on `/mnt/host`, through virtiofs. See section 7. |

The harness does not let QEMU use `io_uring` (`harness/mxh/qemu.py`): the main
loop of QEMU 10.2 can miss a disk request with it. The guest then waits for its
disk, and that looks like a stuck guest. If you start QEMU without the harness
and the guest stops in the firmware or waits for its disk, examine this first.

QEMU loads the kernel and the boot modules directly (multiboot), so the
boot loader is not necessary. The kernel uses `tty00` as the console.

The disks are modern (virtio 1.0) virtio-blk devices in PCI slots 16 and
17. The ramdisk starts `virtio_blk` instance 0 for the system disk.
`guest/rc.local` starts instance 1 for the transfer disk.

To put the system disk on an NVM Express controller, use
`mxh up --root-bus nvme NODE`. Then the kernel gets the boot option
`nvme=yes`, the ramdisk starts the `nvme` driver for `c0d0` (`nda0`), and
`guest/rc.local` starts `virtio_blk` instance 0 for the transfer disk. The
node keeps this setting until you give `--root-bus virtio`.

The memory of each node is 1024 MiB. To change it for all nodes, set
`MXH_MEMORY_MB`. To change it for one node, use `mxh up --memory MB NODE`.
The node keeps this size until you give `--memory 0`. The `himem` suite
needs a node with more than 4.5 GB, for example:

```
mxh destroy node3
mxh up --build latest-amd64 --memory 6144 node3
mxh test --suite himem node3
```
To add QEMU arguments, use `mxh up --qemu-arg ARG`. An `-accel` argument
replaces the default accelerator. For example, to use the emulator and not
KVM: `mxh up --qemu-arg=-accel --qemu-arg=tcg NODE`. With KVM, a node has
the CPU of the host (`-cpu host`), so that the tests run the code for
AES-NI, SSE4.1, AVX and FSGSBASE. A `-cpu` argument replaces it, for example
`mxh up --qemu-arg=-cpu --qemu-arg=qemu64 NODE`. To see the VGA screen,
use `mxh up --gui`, or use `mxh screenshot` to get it as an image.

The nodes have no sound device. The `audio` suite starts the node again
with the HD Audio controller of QEMU (`intel-hda` and the codec
`hda-duplex`) and checks the `hdaudio` driver. The audio back end of QEMU
is `none`, which gives silence to the line input. The monitor command
`wavcapture` writes the line output of the codec to the file `audio.wav` in
the run directory of the node. The programs in `harness/guest/audio` play
known signals on `/dev/sound0`, and the suite finds the samples of the
signals in the WAV file. The suite also checks recording, two programs
that play at the same time, and `select`. After the checks,
the suite starts the node again without the controller.

The `nvme` suite starts the node again with a second disk on an NVM
Express controller (QEMU `nvme`) and starts the `nvme` driver for
`/dev/c2d0`. `blocktest` (`/usr/tests/minix-posix/blocktest`) sends
requests with all kinds of buffers to the driver. The program
`harness/guest/nvme/nvme_rw.c` writes and reads patterns through the block
device, then the suite restarts the driver and reads the patterns again.
MFS on the disk must keep a file across a remount. When the driver stops,
the disk image on the host must have the marker region of `nvme_rw.c`.
Last, the suite boots the node with its system disk on NVM Express.

To give a boot option to the kernel, use `mxh up --boot-opt NAME=VALUE`, for
example `mxh up --boot-opt no_ipc_affinity=1 NODE`. The node keeps its boot
options for each start. `--boot-opt ''` removes them.

A node has two display devices:

| Device | QEMU | MINIX use |
|---|---|---|
| VGA | VMware SVGA II (`-vga vmware`) | Text console; Xorg with the `vmware` driver. |
| Second display | Bochs display (`bochs-display`, PCI 1234:1111) | Framebuffer `/dev/fb0` (`fb` driver). |

The QEMU standard VGA is not the VGA device, because Xorg uses its `vesa`
driver for it, and this driver stops the guest.

The `fb` driver does not start at boot. To start it, run this command in
the guest:

```
minix-service up /service/fb -major 19 -args mode=1280x800
```

The default mode is 1024x768. The pixel format is 32-bit XRGB, and the
virtual screen is two screens high for `FBIOPAN_DISPLAY`. To see the
framebuffer, use `mxh screenshot --fb`.

The disks of a node are in `.mxh/nodes/<node>`. The sockets, the PID file
and the logs are in `$XDG_RUNTIME_DIR/mxh-<id>/<node>`, because the path of
a UNIX socket must be short. The console log is `console.log` in that
directory.

The kernel of a node uses the local APIC and the I/O APIC, and the ACPI
driver gives the PCI interrupt routing (boot options `no_apic=0` and
`acpi=1`), as on real hardware. If the CPU has the x2APIC mode, the kernel
uses it: the registers of the local APIC are then MSRs, which KVM handles
with less work than memory accesses. The boot option `no_x2apic=1` keeps the
xAPIC mode.

The system processes run on the boot CPU. The scheduler puts each user
process on the CPU with the fewest user processes (its home CPU). A user
process that waits for the reply of a server on an other CPU goes to the
CPU of the server, if no other user process uses that CPU. It goes back to
its home CPU when an other user process uses that CPU. Thus a system call
does not wake an idle CPU with an IPI. The boot option `no_ipc_affinity=1`
keeps each user process on its home CPU. The `apic` suite checks the VM
exits of a system call, the CPUs of two workers, and the FPU state of
workers that move between CPUs (`harness/guest/tools/ipcaffinity.c`).

A CPU that has no work polls for work for 50 us before it halts (boot
option `idle_poll_us`; 0 halts at once). A CPU that gives work to a
polling CPU does not send an IPI. During the poll, the interrupts of the
CPU wait. The CPU changes its timer only when the poll ends with no work:
each access to the timer is a VM exit. The `apic` suite counts the halts
of a call to a server on a different CPU, with and without idle polling,
and the VM exits of such a call.

The boot CPU keeps the time. It counts the ticks with the TSC, so the
uptime stays correct when a timer interrupt comes late. When no CPU runs a
process, the boot CPU sets its timer to the first kernel timer (at most one
second ahead) and skips the ticks between: an idle node does not take an
interrupt at each tick. The boot option `no_tickless=1` keeps a timer
interrupt at each tick. The clock ticks 1000 times each second (the boot
option `hz` changes the value): a sleep of 1 ms takes about 2 ms (the
`sleep_resolution` check of the `regress` suite).

The kernel counts the ticks in 64 bits. The low 32 bits are the `clock_t`
values, which wrap after 49.7 days at 1000 Hz. PM, IPC, mqueue and DTrace
calculate the absolute times with the 64-bit values (`getuptime64()` of
libsys). The boot option `tickbase=N` starts the tick counter at N, as
`INITIAL_JIFFIES` of Linux. The `apic` suite starts a node with the
counter 60 seconds before the wrap, and checks the clocks after the wrap
(`harness/guest/regress/tick_wrap.c`).

The `apic` suite checks that the uptime of an idle
node advances as the time of the host, the wakeups of an idle node, that
the I/O APIC entries of the PCI interrupts are level triggered, and the VM
exits of a system call.

The kernel of a node starts also with the boot option `user_exceptions=1`. It
writes each CPU exception of a user process to the console, except traps
(`SIGTRAP`), with the process name, the instruction pointer, the stack
pointer and a stack trace. For example, a general protection fault from an SSE instruction with a bad
stack alignment gives this report. VM reports page faults itself
(`VM: pagefault`).

## 6. Communication with a node

The harness has three channels to a node:

1. **Agent** (`exec`, `push`, `pull`, `test`, `bench`). The build puts
   `harness/guest/rc.local` into the disk image as `/usr/etc/rc.local`
   (variable `RC` of `releasetools/image.functions`). This file starts a
   root shell on `ttyu1` at each boot, when the boot is complete (when
   `getty` runs). It also starts the driver of the transfer disk. The harness sends each
   command as a script and reads the output between two marker lines.
   Only one command at a time can use the agent of a node. The guest
   program `mxhrun` (`harness/guest/tools/mxhrun.c`) runs each command.
   The harness builds it in the guest when the node starts. `mxhrun` stops
   the command at its timeout. It also stops the command, and all the
   processes that the command started, when the host sends the next
   command: then the host side of the command stopped (for example after
   Ctrl-C), and nobody reads its output.
2. **Console** (`console`). This is the system console on `ttyu0`. Use it
   to log in, and to see the kernel messages.
3. **SSH** (`ssh`). The harness forwards a host port to guest port 22.
   `mxh status` shows the port. The base system has no SSH server. Install
   one from pkgsrc before you use this channel.

`push` and `pull` copy files through the transfer disk. The harness writes
a tar archive to the disk, and the guest reads the archive from
`/dev/minix/c1d0` (or the reverse). The maximum size of one transfer is 512 MiB.

**WARNING:** The agent gives root access to the guest without a password.
Use the harness only for development nodes.

## 7. Shared directories (virtiofs)

A node can mount a host directory through virtiofs. This is the fastest
way to move files between the host and a node.

1. Start the node with a shared directory. The node keeps this setting.

   ```
   mxh up node1 --share ~/minix-share
   ```

2. The harness mounts the directory on `/mnt/host` in the guest. Use the
   files there as usual:

   ```
   mxh exec node1 -- ls -l /mnt/host
   ```

3. To remove the setting, use `mxh up node1 --share ''` when the node is
   stopped.

When a node has a shared directory, the harness starts `virtiofsd` for the
node, and gives QEMU a `vhost-user-fs-pci` device with the tag `host`.
The guest memory is then a shared memory object (memfd), because
`virtiofsd` must read and write it. In the guest, the `virtiofs` server
(`minix/fs/virtiofs`) connects the device to the file system. To mount a
share by hand:

```
mount -t virtiofs -o tag=host none /mnt/host
```

The guest server uses the virtio 1.0 interface of `libvirtio`. For the
options and limits of the server, see `virtiofs(8)`.

**CAUTION:** `virtiofsd` runs as your user, without its sandbox. A guest
can change all files in the shared directory that your user can change.
Share only a directory for this purpose.

Speed on KVM (`mxh bench`, median of 3 runs, 64 MiB with `dd bs=64k`):

| Operation | virtiofs | virtio-blk disk | IDE disk |
|---|---|---|---|
| Read, not in the cache | 0.09 s | 0.33 s (raw device) | 10.0 s |
| Write and `sync` | 0.14 s | 0.45 s (MFS on `/usr`) | 270 s |

## 8. Tests

`mxh test NODE --suite SUITE` runs a test suite and writes a log to
`.mxh/results`. The exit status is 0 if all tests pass.

| Suite | Contents | Time |
|---|---|---|
| `smoke` | Harness and basic guest tools: agent, exit status, compiler, file transfer, the OpenRC services and the network at boot time (`rc-status`, the DHCP address of `em0`, the default route), keyboard and mouse input (also from the evdev devices `/dev/input/event0` and `event4`, in reports), framebuffer. With a shared directory, also virtiofs read, write, names and coherence. | 1 minute |
| `threads` | TLS and thread checks. The guest compiles the C programs in `harness/guest/threads` and runs each one for at most 20 seconds. See `docs/kernel-threads.md`. | 1 minute |
| `regress` | Regression checks. Each check shows the root cause of an issue that was found and fixed. The guest compiles the C programs in `harness/guest/regress` and runs each one for at most 20 seconds. Add a check for each issue that you fix (see `AGENTS.md`). | 1 minute |
| `curl` | curl and OpenSSL (`external/mit/curl`, `crypto/external/apache2/openssl`). A Python HTTP server on the host gives a file of random data: `curl -O` in the guest must get the same data, and `curl -f` must fail with status 22 for a file that is not there. Then `harness/guest/curl/tls.sh` makes a test CA and starts `openssl s_server` in the guest: curl must get a file with the CA certificate, refuse the server without it and for a different host name, and use `/etc/openssl/cert.pem` by default. The suite does not use the internet. | 1 minute |
| `dtrace` | DTrace checks. The guest compiles and runs the programs in `harness/guest/dtrace`. | 1 minute |
| `bash` | GNU bash (`external/gpl3/bash`): language features with system support (process substitution, coprocesses, `read -t`), and an interactive shell on a pseudo-terminal with Ctrl+C, Ctrl+Z, `bg`, `fg` and SIGTTIN. The programs are in `harness/guest/bash`. | 1 minute |
| `libs` | Libraries for LXQt (amd64): libffi calls, structures, variadic calls and closures; the xcb-util 0.4 libraries; libxkbcommon keymaps. The programs are in `harness/guest/libs`. | 1 minute |
| `fbsdkpi` | Checks of the FreeBSD driver shim `libfbsdkpi` (amd64, `harness/guest/fbsdkpi`). The check program is FreeBSD kernel code: a bus driver on the root bus with three devices. It checks the kobj dispatch from a device to its bus (`BUS_READ_IVAR`), the attach and detach of the devices, mutexes between four kernel threads, a task on the taskqueue thread of newbus, and callouts (the time, `callout_stop` and `callout_drain`). The suite starts the node again with the `edu` PCI device of QEMU. A FreeBSD driver for it runs in a service (`edu_main.c`) on the PCI bus of the shim: the configuration space, a memory BAR with `bus_space`, an interrupt in an interrupt thread, `bus_dma` with the DMA engine of the device (in the two directions, and through a bounce buffer), and the detach. A thread that starts before the shim reserves the device maps the BAR and sets a policy for the IRQ line. | 1 minute |
| `battery` | Checks of the batteries and the AC adapter of the ACPI service (`minix/drivers/power/acpi/battery.c`). QEMU has no battery. The suite starts the node again with an SSDT (`-acpitable`) that `harness/mxh/aml.py` encodes: two batteries (one in mAh, one in mWh), a battery that is not present, and an AC adapter that is off line. The values of `hw.acpi.battery` and `hw.acpi.acline`, and the output of `apm(8)`, must agree with `BATTERY_EXPECT` in `suites.py`. `harness/guest/battery/acpiio.c` checks the FreeBSD battery ioctls of `/dev/acpi` for each battery and the AC adapter. The suite puts `acpiconf` of FreeBSD and the files that it needs in `/compat/freebsd` (from `base.txz`, see `freebsd.py`), and `acpiconf -i 0` must show the first battery. Without the SSDT, `hw.acpi` must not exist and `apm` must fail. | 1 minute |
| `xorg` | The graphics ports (amd64, see "Ports"): the suite installs `.mxh/ports/ports.tgz` on the node (not if `pkg` installed the package `xorg-server`), stops the `fb` driver and starts the `bochs` KMS driver on the Bochs display. `drmdevice` of libdrm must find the PCI address and IDs of the device, and `modetest` must set 1024x768; the harness reads the test pattern from the screen. `dirtyfb` (`harness/guest/xorg`) checks `DRM_IOCTL_MODE_DIRTYFB`. The X server 26.1 starts with the `modesetting` driver (`harness/guest/xorg/modesetting.conf`), answers `xdpyinfo`, and the screen shows the color of `xsetroot`. A key, a click and a mouse movement reach X through `xf86-input-evdev` (`harness/guest/xorg/xinputread.c`). | 1 minute |
| `vmthreads` | VM with threads (boot option `vm_threads=4`, `docs/vm-threads.md`): processes end in their page faults on all CPUs, the threads do the work of VM, and RS refuses a live update of VM. | 1 minute |
| `apic` | APIC checks: the guest clock keeps the host time, the kernel runs on each CPU, the local APIC vectors, the I/O APIC entries of the PCI interrupts are level triggered, and a system call causes few VM exits (the KVM statistics of the vCPUs, through QMP). | 1 minute |
| `clock` | Boot test of the clock under host load. The suite starts QEMU on one host CPU (`taskset`), with busy loops on that CPU while the node boots. Then it compares the TSC frequency of the kernel (from the time page, `harness/guest/tools/tscfreq.c`) with the rate of the TSC in host time. The kernel must not measure the frequency with a count of timer interrupts: these come late when the host is busy. | 1 minute |
| `stress` | Stress checks (`STRESS_CHECKS` in `harness/mxh/suites.py`). They look for races that a regression check finds only now and then: the same programs for minutes, and `vfs_race.c`, which runs 4 processes of 8 threads that do random calls on the same file descriptors (`open`, `close`, `dup2`, `select`, `poll`, `fork` and more). The suite is not in the default suites of `mxh check`: run it when a change can cause a race, and the nightly CI job runs it. Use 2 CPUs or more. | 10 minutes |
| `halt` | Halts the node 12 times while 40 processes open and read files (`harness/guest/regress/halt_busy.c`). Each time, the node must go off without a panic. Use 4 CPUs. | 4 minutes |
| `ufs` | UFS (`docs/ufs.md`, amd64, `harness/guest/ufs`), on a vnd disk and on the RAM disk. `tools.sh`: `newfs`, `tunefs`, `dumpfs` and `growfs`, and `fsck_ffs` repairs an error. `fs.sh`: the file operations of the `ufs` service on UFS1 and UFS2, also mapped files. `stress.sh`: processes that use the file system at the same time. `ramdisk.sh`: UFS on `/dev/md0`; `hwtest.py` runs it on a real computer. After each unmount, `fsck_ffs` must find no error. | 3 minutes |
| `zfs` | OpenZFS as a user program (`docs/zfs.md`, amd64). `zdb` reads a RAID-Z pool that Linux made (`harness/guest/zfs`), `ztest` does random operations on a pool, and `zdb` of the host, if there is one, reads this pool. Then the service: files, processes and snapshots in a dataset, 10 mounts at the same time, the repair of a damaged disk, and the import of a pool during the boot after a power failure. | 6 minutes |
| `posix` | MINIX test programs in `/usr/tests/minix-posix`. Use `--only "1 2 74"` for some tests. | 30 minutes |
| `kyua` | NetBSD ATF tests in `/usr/tests`. | Hours |
| `amd64-boot` | Boot test of the amd64 port. It does not use a node. Build first with `mxh build --arch amd64 --checks-only`: this builds the amd64 toolchain, the libraries, the kernel, the boot modules with the boot RAM disk, `harness/guest/amd64/bootcheck.c` and `harness/guest/amd64/initcheck.c`. The kernel starts the boot check as its first process. The boot check makes kernel calls with `int` and with `syscall`, waits for clock interrupts and uses the FPU. The suite reads the serial console. See `docs/amd64.md`. | 10 seconds |
| `amd64-init` | Boot test of the amd64 system servers. It does not use a node. Build first with `mxh build --arch amd64 --checks-only`. The suite boots the real boot modules with the init check as the init module. The init check looks for addresses above 4 GB that a 32-bit field truncates, and runs `fork`, `exec` and `wait`. The suite reads the serial console. See `docs/amd64.md`. | 15 seconds |
| `amd64-disk` | Boot test of the amd64 system from a disk. It does not use a node. Build first with `mxh build --arch amd64`. The suite boots the latest amd64 snapshot with the disk image on an IDE disk (at_wini), through a copy-on-write overlay. It checks that the root file system is mounted, that at_wini uses DMA, and that the system comes to the login prompt with no panic. | 1 minute |
| `usb-boot` | Boot test of the USB image (see "USB images"). It does not use a node. The suite makes the image from the last amd64 SMP build, and starts it in QEMU from a USB stick on an xHCI controller with SeaBIOS and with UEFI (OVMF), and from a CD with UEFI. It selects the serial console entry of the GRUB menu. It checks that the RAM disk is the root file system, that no disk driver starts although the machine has a disk, and that the system comes to the login prompt with no panic. With UEFI, it also checks the clock and the text on the screen, and makes the kernel panic to check that the screen shows the message. | 3 minutes |
| `netboot-install` | Installation from the network boot (see "Network boot"). It does not use a node. The suite makes the network boot files of the last amd64 SMP build from the packages (`--from-packages`) with the packages of minix-base, and boots them with SeaBIOS. `minix-install` must get the file `SETS` and the packages of the compiler from the web server, and install them on a virtio disk; `pkg -r` of the installed disk must know them. Run `mxh build packages` first. | 10 minutes |
| `netboot-boot` | Boot test of the network boot (see "Network boot"). It does not use a node. The suite makes the network boot files of the last amd64 SMP build with the sets of minix-base, gives them with a web server on the host, and starts iPXE in QEMU from a USB stick with SeaBIOS (`ipxe.usb`) and with UEFI (`ipxe-efi.img`, OVMF). It checks that GRUB gets `grub.cfg` over HTTP, and that the system comes to the login prompt with the RAM disk as the root file system and with no panic. | 10 minutes |
| `qcow2-boot` | Boot test of the writable disk image (see "Writable disk images"). It does not use a node. Make the image first with `mxh build qcow2 --arch amd64 --smp`. The suite starts the image in QEMU with SeaBIOS and GRUB, from an IDE disk, a virtio disk and a SATA disk, with UEFI (OVMF) from a virtio disk and an NVMe disk, and from a USB stick (xHCI) on a computer whose SATA disk has ext4, on a copy-on-write overlay. In the USB boot, the root file system, `/usr` and `/home` must be on the stick (`da0`), and the SATA disk must also be there (`ada0`). It selects the serial console entry of the GRUB menu and logs in as root. In the first boot it writes a file; in the other boots the file must be there. It also checks that `lsblk` shows the EFI system partition, that an empty CD drive is not a disk, that a disc in it has the correct size, and that there is no panic. | 3 minutes |
| `install-packages` | Installation of a system from packages (see "Images from packages"). It does not use a node. Run `mxh build packages` first. The suite makes a USB image from the packages, and does the test of the `install` suite on a virtio disk. `minix-install` adds the packages of the compiler and of X11 with `pkg`. On the installed system, `pkg` must know these packages and find no changed file. | 5 minutes |
| `install` | Installation on a disk (see "Installation on a disk"). It does not use a node. The suite makes the USB image from the last amd64 SMP build. For an IDE, a SATA (AHCI), an NVMe and a virtio disk, it starts the image in QEMU from a USB stick, runs `minix-install`, and starts the computer two times from the disk without the stick. The SATA test uses UEFI (OVMF); the NVMe disk starts with a BIOS and then with UEFI. It checks that `minix-install -n` and a wrong disk name change nothing, and that the root file system has no errors. It cuts the power immediately after the installation. It also checks the host name, the time zone, the mount points and `/boot`, and that the files of the first boot are there in the second boot. | 15 minutes |
| `makefs` | Large UFS images. It does not use a node. The suite makes a UFS1 image and a UFS2 image of 2.4 GB with the `nbmakefs` of the last `mxh build --arch amd64 --smp`. A byte offset above 2 GB must not overflow. | 1 minute |
| `update` | Updates with `minix-update` (see "Images from packages"). It does not use a node. Run `mxh build packages` first. The suite makes the qcow2 image from the packages, and two more releases on the host: the same files with new versions, and the same with the next interface number. On the image, `minix-update` must update all packages to the release with new versions and copy the new kernel, and the image must start again with it. With the release of the next interface, `minix-update` must only download the packages; at the next start `/etc/rc` must install them and start the computer again, and the system must then have that release. | 15 minutes |
| `freebsd-runtime` | The package `freebsd-runtime` (see "Packages"). Run `mxh build packages --arch amd64 --smp --with-freebsd` first. `pkg add` installs the package on the node; then the link `/compat/freebsd`, the user database, the hints file of `ld-elf.so.1`, FreeBSD `sh`, `ls` and `awk`, and `pkg check` must work. `freebsd-pkg` must get FreeBSD `pkg` from `pkg.FreeBSD.org` (the node needs the Internet), and install the FreeBSD package `jq`, which must run. Last, `pkg delete` must remove the files. | 3 minutes |
| `packages` | The packages of the base system (see "Packages"). It does not use a node. The suite makes the packages of the last amd64 SMP build. It installs `minix-curl` in an empty directory and checks that the packages of its shared libraries come with it. It installs all packages in an empty directory, and compares each file, its mode and its contents with the sets. It also checks that no file contains the path of the checkout. Last, it checks the interface number: `distrib/packages/interface` has the digest of the message headers, and an upgrade of a test package that needs the next interface also upgrades the kernel, or `pkg` refuses it if the kernel is locked. It checks how `mxh build --prebuilt` selects a release. If `mxh build ports` built the ports, it also makes the packages with the ports in a temporary repository: each port must be a package, and the system from these packages must be equal to the sets with the files of the ports. | 5 minutes |
| `pkg-publish` | Signed releases (`mxh publish`). Run `mxh build packages` first. The host makes two test keys and publishes releases into a temporary directory: the second release must have hard links to the packages of the first, and `latest` must point to it. With a fake Jenkins server, `mxh publish --jenkins` must publish a stable build of `master` one time, and refuse a build of a different branch. A Python HTTP server on the host gives the releases. `pkg` of the node trusts one key: it must get the catalogue and a package, and refuse a package with a changed byte, a catalogue of the other key, and a revoked key. | 2 minutes |
| `pkg-install` | Install all packages with `pkg` of MINIX-CS, as an installer does. Run `mxh build packages` first. The suite starts the node again with an empty second disk on an NVM Express controller and makes a UFS file system on it. It copies the repository to the disk and installs all packages into an empty root. `pkg check` must find no changed file and no missing dependency, and the programs and libraries must be equal to the system of the node. Then programs of the new root run in a chroot, and `pkg` removes all packages. | 10 minutes |
| `usb` | USB input (`minix/drivers/usb/xhci`). The suite starts the node again with the xHCI controller of QEMU, a USB keyboard, a USB mouse and a USB tablet, and reads `/dev/kbdmux0` and `/dev/sysmouse` (`harness/guest/usb/inputread.c`). It checks the key events in order, key repeat (with the guest clock), relative motion and buttons, absolute positions of the tablet (also as `EV_ABS` of `/dev/input/event8`), the removal and the addition of the keyboard, and a stop and start of the driver (a key while the driver is stopped must not give an interrupt storm). Then it adds a USB stick with QMP and checks the disk node `/dev/daN` and its partition, a read and a write, the removal of the stick (the node and `usb_storage` go), and the addition of the stick again. | 2 minutes |


### The panel of a laptop: `screencam`

The JetKVM shows only the HDMI output. To see the internal panel of a
laptop, hang a webcam above the laptop and take a picture of the panel:

    harness/bin/screencam -o /tmp/screen.jpg

The program uses ffmpeg. It takes the first V4L2 device in
`/dev/v4l/by-id` with "HD" and "Webcam" in its name, or the device in
`SCREENCAM_DEVICE` or `--device`. It skips 30 frames, so that the
exposure is stable, turns the picture by 180 degrees (the camera hangs
upside down), and writes the path of the picture. `--watch SECONDS` takes
a picture each SECONDS seconds (`--count N` stops after N pictures).
`--crop W:H:X:Y` keeps only a part of the picture, and `--size WxH` sets
the size (default 1920x1080).

### Parallel checks

`mxh check` runs suites at the same time, each on its own new node. The
command makes the disk of each node from the build, starts the node, runs
the suite and then destroys the node. Each test of the `posix` suite is a
job of its own. A node that passed a posix test runs the next posix test
without a new start. When a job fails, its node stays, stopped, for an
examination, and takes no more jobs. At the end, the command shows a table
with the passes, the failures and the time of each suite, and the log of
each job that failed.

```
mxh check --build latest-amd64-smp --cpus 2
mxh check --suites smoke,threads,regress,dtrace,apic,posix
mxh check --boot-opt ipc_fast=1
```

* With no `--suites`, the command runs `smoke`, `threads`, `regress`,
  `dtrace` and `apic`.
* All nodes take their jobs from one queue. The command records the time
  of each job in `.mxh/results/check-times.json`, and starts the jobs that
  took the most time first in the next check.
* The command uses the nodes from `node4` that do not exist, thus it does
  not touch a node that a person or another session made. `--nodes` gives
  other nodes; then the command uses each of them that does not run. It
  runs at most (host CPUs / node CPUs) nodes at the same time (`--jobs`
  gives a different number).
* The exit status is 0 if all jobs pass.

The host unit tests of the harness are in `harness/tests`. To run them:

```
cd harness && python3 -m unittest discover -s tests -t .
```

## 9. Captures of stuck nodes

When a node does not answer, keep its state before you stop it. Then you
can examine the memory of each process, with the symbols and the debug
information of the build of the node.

### Make a capture

```
mxh capture node1 --reason "boot stops at Building databases"
```

The guest stops. The capture is a directory in `.mxh/captures`. It holds
all guest memory (`memory.elf`), the registers of each CPU, the local APIC
of each CPU (`lapic.txt`: an interrupt in the IRR that no CPU took), the
machine state (`vmstate`), copies of the disks, the console log and the
screen.
Use `--resume` to let the guest continue after the capture. Use
`mxh capture --list` to show the captures.

The harness makes a capture automatically in these cases:

* `mxh up` waits for the agent, but the agent does not answer.
* `mxh test` does not get an answer from the guest in time.

The error message gives the capture directory.

### Examine a capture

```
mxh inspect                      # process report of the latest capture
mxh inspect CAPTURE vfs          # GDB on the memory of VFS
mxh inspect CAPTURE pm --ex 'p mproc[5]' --ex bt
mxh inspect CAPTURE kernel       # GDB on the kernel
```

The process report shows each process of the kernel process table: its
endpoint, name, program counter, and what it waits for ("send to vfs",
"receive from ANY"). If processes wait for each other in a cycle, the
report shows the cycle as a deadlock.

GDB gets the program file of the process from the build snapshot of the
node: the kernel, the boot modules and the programs in `/service`. These
files have debug information (see `share/mk/minix.service.mk`), so GDB knows
the types of all variables. The core file has the saved registers of the
process, so `bt` shows where the process waits. For other programs (for
example a test program), GDB uses the program file and the shared
libraries in the DESTDIR of the build of the same architecture. These are
the files of the capture only if no build came after the build of the
capture. Without them, GDB has the memory and the registers, but no
symbols.

On amd64, a process that waits is in the IPC entry code that the kernel
maps into each process. This code has no unwind information for GDB, so
the harness gives GDB the registers of its caller.

How it works: each MINIX process has its own page table. The harness walks
the page table of the process in the physical memory dump: 32-bit paging
(4 KiB and 4 MiB pages) on i386, 4-level paging (4 KiB, 2 MiB and 1 GiB
pages) on amd64. It writes an ELF core file of the virtual address space
to `CAPTURE/inspect/`.

### Kernel event trace

The kernel can write events into a ring for each CPU (1024 events for
each CPU; a new event replaces the oldest event). Use the trace to see
the order of events on all CPUs, for example a request to another CPU and
the time until that CPU does it.

1. Start the node with the classes of events. The node keeps this
   setting; `--ktrace ''` removes it. The harness gives the kernel the
   boot parameter `ktrace=MASK`.

   ```
   mxh up node2 --cpus 4 --ktrace all
   ```

2. Make the problem occur, then make a capture (`mxh capture node2`).
3. Show the events of all CPUs, in the order of their time stamps. The
   time is in microseconds before the last event.

   ```
   mxh inspect --timeline --last 200
   mxh inspect --timeline --cpu 1 --match pm
   ```

| Class | Events |
|---|---|
| `sched` | A process goes on or off a run queue, the CPU returns to a process, the CPU halts or wakes. |
| `ipi` | IPIs, requests to other CPUs (stop, save the FPU, leave a process) and the time until they are done. |
| `lock` | The time that a CPU waits for the big kernel lock when it enters the kernel. For each system call, the time that the CPU holds the lock, in three parts: the entry (time accounting), `do_ipc()`, and the selection and preparation of the next process (`HOLD`). |
| `rts` | Each change of the RTS flags of a process. |
| `call` | IPC calls and kernel calls. |

Each event costs a few nanoseconds; a class that is not set costs one
test. With `all`, 1024 events are a few milliseconds of a busy system: make
the capture soon after the problem, or use fewer classes. The event types
and their arguments are in `minix/kernel/ktrace.h`.

### Start the machine again

```
mxh revive CAPTURE
```

QEMU loads the machine state of the capture and stays stopped. Connect GDB
to its GDB server (the command shows the port) and continue the machine
from the point of the capture. The machine uses copies of the disks and is
not connected to the network of the nodes. A capture of a node with a
shared directory (virtiofs) has no machine state, because QEMU cannot save
the state of a virtiofs device.

### Core files of processes

```
mxh pull node2 /tmp/core.698 /tmp/cores/
mxh core /tmp/cores/core.698 --ex bt
```

When a process stops on a signal that makes a core file, VFS writes
`core.PID` in the working directory of the process. To get a core file of a
process that runs, send it SIGABRT or SIGQUIT. The `mxh core` command reads
the core file on the host, writes `FILE.gdb` in a format that GDB reads,
and starts GDB. A MINIX core file has the registers in a "MINIX-CORE" note,
which GDB does not know.

* The program file is the command of the core file in the installed tree of
  the latest build (DESTDIR) of the architecture. Give a different file with
  `--program`, for example a program that you compiled on the node.
* GDB loads the shared libraries from the installed tree. Give a different
  tree with `--sysroot`.
* On amd64, if the process stopped in an IPC entry routine of the kernel,
  GDB starts at the caller of the routine. The core file does not have the
  routines.
* With `--ex`, GDB runs the commands and stops. Without `--ex`, GDB is
  interactive.

On a real computer, copy the core file with `scp`. The RAM disk is small:
delete core files after you copy them.

## 10. Benchmarks

`mxh bench` runs a set of workloads on a node: process creation, file
creation, file system read and write, raw disk read and compilation. Each
workload runs 3 times (`--repeat`). If the node has a shared directory,
the benchmarks also read and write 64 MiB through virtiofs. The harness measures the wall time on
the host and subtracts the time of an empty agent command. Add `--boot` to
also measure the time from QEMU start to a ready agent.

The harness writes each result to `.mxh/bench` as JSON, with the git
revision and the host data. To compare two results:

```
mxh bench compare BASE NEW
```

BASE and NEW are file names, or unique parts of file names.

Use the same host and the same node settings for results that you compare.
Stop other heavy work on the host before you run benchmarks.

## 11. MINIX file systems on the host

The file systems of the disk images are UFS2 (root, `/usr` and `/home`).
Older images and many test disks have MFS V3. A kernel mount on the host
needs root access, thus the harness has its own readers for UFS1, UFS2 and
MFS V3, in raw images and qcow2 images. They need no root access. The
harness finds the type of the file system itself.

TARGET is a node name, `build:` (the latest build), `build:SNAPSHOT`, or the
path of an image file. `--part` selects the partition: `root`, `usr`,
`home` or a number from 0 to 3.

- Show a directory: `mxh fs ls node1 /etc`
- Show a file: `mxh fs cat node1 /etc/rc.local --part usr`
- Copy a file or a directory to the host: `mxh fs get node1 /etc/rc.conf .`
- Mount with FUSE: `mxh mount node1 /tmp/n1usr --part usr`
- Unmount: `mxh umount /tmp/n1usr`

These functions only read. To change files in a guest, use `push` or the
agent.

**CAUTION:** If the node runs, its disk can change during the read. The
result can then be incorrect. Stop the node for a correct view.

## 12. Design decisions

**QEMU without libvirt.** The harness starts `qemu-system-i386` directly
and controls it through QMP and UNIX sockets. The reasons are:

- The harness needs no system service and no root access.
- Each node is one process with one directory. It is easy to see and to
  remove.
- The next tasks (for example virtiofs) need new QEMU devices and options.
  Direct QEMU arguments are faster to change than libvirt domain XML.

If a task needs libvirt later, it is possible to add a libvirt back end to
`node.py`, because only `Machine.launch` and `Machine.stop` start and stop
QEMU.

**An agent on a serial port.** The MINIX base system has no SSH server and
no virtio-serial driver. A serial port works with all MINIX versions and
needs no network configuration.

**Flow control on the serial port.** The serial port of QEMU has no flow
control: QEMU sends a byte when the UART has room. When the input buffer
of the TTY driver is almost full, the driver disables the receive
interrupt of the UART (`istop()` in
`minix/drivers/tty/tty/arch/i386/rs232.c`). The bytes then stay in QEMU
until the driver has room again. The `smoke` suite checks that a slow
reader gets all bytes.

**A transfer disk for files.** A serial port is too slow for large files.
A raw disk with a tar archive needs no guest driver and no network. With a
shared directory (section 7), virtiofs is also available.

**Idle interrupts on KVM.** The idle loop (`halt_cpu`) does `sti; hlt`.
KVM can deliver the wake-up interrupt with the saved address of the `hlt`
instruction, not of the next instruction. The kernel clears IF in the
saved flags, thus `iret` would execute `hlt` again with interrupts
disabled, and the CPU would stop. The interrupt return (macro
`IDLE_INT_RETURN_FIXUP` in `minix/kernel/arch/i386/sconst.h`) moves the
saved address past the `hlt`.

## 13. Limits

- The UFS and MFS readers and the FUSE mount are read-only.
- The virtiofs server shows no symbolic links and no special files.

## 14. Source files

| File | Contents |
|---|---|
| `bin/mxh` | Command start point. |
| `mxh/cli.py` | Command line. |
| `mxh/config.py` | Paths and settings. |
| `mxh/build.py` | Build container and build snapshots. |
| `mxh/node.py` | QEMU processes, nodes, file transfer. |
| `mxh/agent.py` | Agent protocol. |
| `mxh/channel.py` | Serial port and QMP connections. |
| `mxh/suites.py` | Test suites and benchmarks. |
| `mxh/check.py` | Suites in parallel on new nodes (`mxh check`). |
| `mxh/capture.py` | Captures of nodes, and `revive`. |
| `mxh/core.py` | Core files of MINIX processes, for GDB on the host. |
| `mxh/inspect.py` | Memory dump reader, page walk, core files for GDB, process report. |
| `mxh/ktrace.py` | Kernel event trace: classes, decoder, timeline. |
| `mxh/mfs.py` | Readers for MFS V3, MBR, raw and qcow2. |
| `mxh/ufs.py` | Reader for UFS1 and UFS2. |
| `mxh/fuse.py` | FUSE server (kernel protocol, through `fusermount3`). |
| `guest/rc.local` | Agent start script for the guest. |
| `mxh/cache.py` | Build cache: build tools, compiler cache, source archives. |
| `mxh/services.py` | Builds of only the kernel and the services. |
| `mxh/prebuilt.py` | Builds from published packages (`--prebuilt`). |
| `mxh/turns.py` | Builds of all worktrees take turns. |
| `ci/` | The CI server: `Jenkinsfile`, `jenkins.yaml`, `plugins.txt`, `setup.sh` (see "CI"). |
| `build/Containerfile` | Build container. |
| `build/tool-sources.txt` | Source files of the build tools (key of the tool cache). |
| `tests/` | Host unit tests. |

## 15. CI

The CI is a Jenkins server on its own computer, the virtual machine `ci`
(Debian 13). It builds MINIX-CS with the harness, boots the images, runs
test suites, and keeps the images of each build for download.

* Web page: `http://10.2.0.80:8080/`. The job is `minix-cs`.
* Each new commit of `master` starts a build. Jenkins examines GitHub each
  10 minutes. One build runs at a time.
* To start a build, open the job and click "Build with Parameters":

  | Parameter | Default | Meaning |
  |---|---|---|
  | `REF` | `master` | The branch, tag or commit to build |
  | `X11` | on | Also build X11. The images then have X11 |
  | `SUITES` | `smoke,regress` | The suites for `mxh check`. Empty: no tests |

* A build does these steps: `mxh build --arch amd64 --smp --x11`, the `packages`
  suite (only for `master`; it makes the packages, see "Packages"), then
  `mxh share qcow2 usb` (make the two images and boot them), then
  `mxh check` with the suites.
* The artifacts of a build are the disk image (`.qcow2`), the USB image
  (`-usb.img`, with the installer `minix-install`), `SHA256SUMS`, `VERSION`
  and the logs of the test suites. The names of the images do not have the
  date and the commit, thus the links to the images of the last good build
  do not change. The page of the job has these links:

  | File | Link |
  |---|---|
  | USB image | `http://10.2.0.80:8080/job/minix-cs/lastSuccessfulBuild/artifact/images/minix-cs-amd64-smp-x11-usb.img` |
  | Disk image | `http://10.2.0.80:8080/job/minix-cs/lastSuccessfulBuild/artifact/images/minix-cs-amd64-smp-x11.qcow2` |

  `VERSION` tells the commit of the build and the names that `mxh share`
  gave the images (see "Images for people"). A build without X11 has
  images without `-x11` in their names.
* A build that fails a test is "unstable" (yellow), not "failed" (red).
  Its images are available, and the link `lastSuccessfulBuild` includes
  it. Use `lastStableBuild` for the images of the last build that passed
  all tests.
* The packages are in `packages/minix-amd64-smp` of the artifacts. A package
  that did not change keeps the version of the earlier build. A build without
  X11 has no X11 packages.
* Jenkins keeps the logs of 500 builds, and the images of the last 40.
* The job `minix-cs-stress` runs each night. It builds `master` and runs
  the suite `stress` (races; see "Tests"), which is not in the default
  suites. It has the same parameters as `minix-cs` (default `SUITES`:
  `stress`), its own workspace, and the one executor of the server: it
  waits for a build of `minix-cs`.

### Published packages

The CI computer publishes the packages of the last stable build of `master`
as signed releases (`docs/packaging.md`, "Hosting" and "Signatures").
`harness/ci/publish/setup.sh` makes this, run as root one time:

* The account `mxhsign` has its own checkout of `master`
  (`/mnt/ci/mxhsign/minix`) and the daily key
  (`/home/mxhsign/keys/daily.key`). Only `mxhsign` can read the key and
  write to `/mnt/ci/pkg`. Jenkins has no access to the key.
* `mxh-publish.timer` starts `mxh publish --jenkins` each hour. It takes the
  packages of the last stable build (`lastStableBuild`: all tests passed) of
  the job `minix-cs`, if the build is of `master` and the latest release does
  not have them. The release is `/mnt/ci/pkg/amd64/TIME-bNUMBER`, with the
  number of the build in the file `BUILD`.
* `mxh-pkg-www.service` gives `/mnt/ci/pkg` to the local network, read only,
  on port 8081. The address of the repository is
  `http://10.2.0.80:8081/amd64/latest`.
* The script shows the fingerprint file of the daily key. The systems trust
  the key with this file in `/usr/share/keys/pkg/trusted`.

### Files and directories

| Path | Contents |
|---|---|
| `harness/ci/Jenkinsfile` | The steps of the job. Jenkins reads it from `master` |
| `harness/ci/jenkins.yaml` | The settings of Jenkins and of the job: parameters, triggers, access (Configuration as Code) |
| `harness/ci/plugins.txt` | The Jenkins plugins |
| `harness/ci/setup.sh` | Installs or updates the server |
| `harness/ci/publish` | The publishing of the packages: `setup.sh` and the systemd units (see "Published packages") |
| `/mnt/ci/pkg` on `ci` | The releases of the packages |
| `/mnt/ci/jenkins` on `ci` | `JENKINS_HOME`: the builds, the logs and the artifacts |
| `/mnt/ci/work` on `ci` | The workspace of each job (checkout and `.mxh`), the build cache. Each build leaves a snapshot of more than 1 GB in `.mxh/builds`, thus it is not on the small disk of the system |

The web page cannot change the settings. To change them, change the files
in `harness/ci`, push them, and run the setup script on `ci`:

```
ssh ci
git clone https://github.com/JustAWhiteBloodCell/minix.git   # one time
cd minix && git pull && harness/ci/setup.sh
```

The script installs the packages (Jenkins from `pkg.jenkins.io`, QEMU,
Podman, OVMF, GRUB), the plugins, and the systemd settings of Jenkins. It
starts Jenkins as the user that runs the script, with access to KVM. It is
idempotent. Change of the `Jenkinsfile` only: push it, no setup is
necessary.
