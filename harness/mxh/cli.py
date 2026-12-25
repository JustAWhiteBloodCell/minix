"""Command line of the MINIX development harness. Run 'mxh --help'."""

import argparse
import os
import select
import shutil
import signal
import stat
import sys
import tempfile
import termios
import time
import tty
from pathlib import Path

from . import (amd64, build, capture, check, config, core, fuse, images, inspect, ktrace, mfs,
               packages, ports, prebuilt, suites, turns, ufs)
from .channel import SerialChannel
from .config import MAX_NODES, Config, HarnessError
from .node import FB_DISPLAY_ID, Node, run_root

ESCAPE = b"\x1d"  # Ctrl-]


def _nodes(cfg: Config, names: list[str], all_nodes: bool = False,
           existing: bool = False) -> list[Node]:
    if all_nodes:
        nodes = [Node(cfg, f"node{i}") for i in range(1, MAX_NODES + 1)]
        return [n for n in nodes if n.exists()] if existing else nodes
    return [Node(cfg, name) for name in (names or ["node1"])]


# --- Build ------------------------------------------------------------------

def cmd_build(cfg: Config, args) -> int:
    if args.action == "list":
        for item in build.list_snapshots(cfg):
            dirty = " (uncommitted changes)" if item["dirty"] else ""
            print(f"{item['name']}  {item['created']}{dirty}")
        return 0
    if args.action == "shell":
        build.run_in_container(cfg, ["bash"], {"OBJ": str(cfg.obj)})
        return 0
    with turns.build_turn(cfg, f"mxh build {args.action or ''}".strip()):
        return _build(cfg, args)


def cmd_share(cfg: Config, args) -> int:
    return images.share(cfg, args.kinds or list(images.KINDS))


def cmd_publish(cfg: Config, args) -> int:
    if args.make_key:
        pub = packages.make_key(cfg, Path(args.make_key))
        print(f"mxh: public key {pub}; a file in /usr/share/keys/pkg/trusted with this "
              f"text makes pkg trust it:")
        print(packages.fingerprint(pub), end="")
        return 0
    if not args.to or not args.key:
        raise HarnessError("give --to and --key (or --make-key)")
    if args.jenkins:
        packages.publish_from_jenkins(cfg, args.jenkins, args.job, Path(args.to).resolve(),
                                      args.arch, Path(args.key).resolve(), args.keep)
        return 0
    source = Path(args.source) if args.source else \
        packages.repository(cfg, args.arch, True)
    packages.publish(cfg, source.resolve(), Path(args.to).resolve(), args.arch,
                     Path(args.key).resolve(), args.release, args.keep)
    return 0


def _build(cfg: Config, args) -> int:
    if args.action == "usb":
        build.usb_image(cfg, arch=args.arch, smp=args.smp, x11=args.x11,
                        sets=args.sets, overlay=args.overlay,
                        from_packages=args.from_packages)
        return 0
    if args.action == "qcow2":
        build.qcow2_image(cfg, arch=args.arch, smp=args.smp, x11=args.x11, sets=args.sets,
                          image_only=args.image_only, from_packages=args.from_packages,
                          zfs=args.zfs)
        return 0
    if args.action == "packages":
        if args.interface:
            packages.set_interface(cfg, args.interface)
        packages.make(cfg, args.arch, args.smp, with_ports=args.with_ports,
                      with_freebsd=args.with_freebsd)
        return 0
    if args.action == "ports":
        if args.arch != "amd64":
            raise HarnessError("the ports need --arch amd64")
        ports.build_ports(cfg, args.port or [], smp=args.smp)
        print(f"mxh: the ports are in {ports.stage_archive(cfg)}")
        return 0
    if args.action == "netboot":
        if not args.url:
            raise HarnessError("netboot needs --url, the address of the web server "
                               "of the host (for example http://192.168.0.10:8770/)")
        build.netboot(cfg, args.url, arch=args.arch, smp=args.smp, x11=args.x11,
                      sets=args.sets, overlay=args.overlay,
                      from_packages=args.from_packages)
        return 0
    if args.prebuilt:
        if args.action not in (None, "run") or args.image_only or args.full or not args.zfs:
            raise HarnessError("--prebuilt is only for 'mxh build' without an action, "
                               "--image-only, --full and --no-zfs")
        build.prebuilt_build(cfg, args.prebuilt, x11=args.x11, arch=args.arch, smp=args.smp)
        return 0
    if args.arch == "amd64":
        if args.smp:
            # The check programs of the amd64 suites use the build without SMP.
            build.build(cfg, image_only=args.image_only, x11=args.x11, arch="amd64",
                        smp=True, full=args.full, zfs=args.zfs)
            return 0
        if not args.checks_only:
            build.build(cfg, image_only=args.image_only, x11=args.x11, arch="amd64",
                        full=args.full, zfs=args.zfs)
        amd64.build_amd64(cfg)
        return 0
    build.build(cfg, image_only=args.image_only, x11=args.x11, smp=args.smp,
                full=args.full, zfs=args.zfs)
    return 0


# --- Node lifecycle ---------------------------------------------------------

def cmd_up(cfg: Config, args) -> int:
    names = args.nodes or [f"node{i}" for i in range(1, args.count + 1)]
    for node in _nodes(cfg, names):
        if args.fresh and node.exists():
            node.destroy()
        if not node.exists():
            node.create(args.build)
        if args.share is not None:
            node.set_share(Path(args.share) if args.share else None)
        if args.memory is not None:
            node.set_memory_mb(args.memory or None)
        if args.cpus is not None:
            node.set_cpus(args.cpus or None)
        if args.ktrace is not None:
            node.set_ktrace(ktrace.parse_mask(args.ktrace) or None)
        if args.boot_opt is not None:
            node.set_boot_opts([opt for opt in args.boot_opt if opt])
        if args.root_bus is not None:
            node.set_root_bus(args.root_bus)
        if node.machine.running():
            print(f"{node.name}: runs already")
            continue
        seconds = node.start(gui=args.gui, extra=args.qemu_arg, wait=not args.no_wait)
        ready = f"ready in {seconds:.1f} s" if seconds is not None else "started"
        print(f"{node.name}: {ready} (build {node.info()['build']})")
    return 0


def cmd_down(cfg: Config, args) -> int:
    for node in _nodes(cfg, args.nodes, args.all, existing=True):
        if node.machine.running():
            node.machine.stop(force=args.force)
            print(f"{node.name}: stopped")
    return 0


def cmd_restart(cfg: Config, args) -> int:
    for node in _nodes(cfg, args.nodes):
        node.machine.stop(force=args.force)
        seconds = node.start()
        print(f"{node.name}: ready in {seconds:.1f} s")
    return 0


def cmd_destroy(cfg: Config, args) -> int:
    for node in _nodes(cfg, args.nodes, args.all, existing=True):
        if node.exists():
            node.destroy()
            print(f"{node.name}: destroyed")
    return 0


def cmd_status(cfg: Config, args) -> int:
    print(f"{'node':6} {'state':8} {'ssh port':8}  {'build':32} share")
    for i in range(1, MAX_NODES + 1):
        node = Node(cfg, f"node{i}")
        if not node.exists():
            if i < check.FIRST_POOL_NODE:  # show only the nodes that exist of the pool
                print(f"{node.name:6} {'-':8}")
            continue
        running = node.machine.running()
        port = node.machine.runtime().get("ssh_port", "-") if running else "-"
        print(f"{node.name:6} {'running' if running else 'stopped':8} {port!s:8}  "
              f"{node.info()['build']:32} {node.share() or '-'}")
    return 0


# --- Communication ----------------------------------------------------------

def cmd_screenshot(cfg: Config, args) -> int:
    node = Node(cfg, args.node)
    path = Path(args.file or f"{node.name}-screen.png")
    node.screenshot(path, device=FB_DISPLAY_ID if args.fb else None)
    print(f"mxh: wrote {path}")
    return 0


def cmd_console(cfg: Config, args) -> int:
    """Connect the terminal to the system console of a node. Ctrl-] disconnects."""
    node = Node(cfg, args.node)
    node.require_running()
    if not sys.stdin.isatty():
        raise HarnessError("the console needs a terminal")
    print(f"mxh: console of {node.name}; type Ctrl-] to disconnect\r")
    old = termios.tcgetattr(sys.stdin)
    with SerialChannel(node.machine.console_sock) as chan:
        try:
            tty.setraw(sys.stdin)
            chan.send(b"\n")
            while True:
                ready, _, _ = select.select([sys.stdin, chan.sock], [], [])
                if chan.sock in ready:
                    data = chan.sock.recv(65536)
                    if not data:
                        break
                    os.write(sys.stdout.fileno(), data)
                if sys.stdin in ready:
                    data = os.read(sys.stdin.fileno(), 1024)
                    if ESCAPE in data:
                        break
                    chan.send(data)
        finally:
            termios.tcsetattr(sys.stdin, termios.TCSADRAIN, old)
    print("\nmxh: disconnected")
    return 0


def cmd_exec(cfg: Config, args) -> int:
    node = Node(cfg, args.node)
    command = " ".join(args.command) if len(args.command) > 1 else "".join(args.command)
    if command == "-":
        command = sys.stdin.read()
    if not command.strip():
        raise HarnessError("no command: use 'mxh exec NODE -- COMMAND'")
    result = node.run(command, timeout=args.timeout,
                      on_output=lambda text: print(text, end="", flush=True))
    return result.status


def cmd_push(cfg: Config, args) -> int:
    Node(cfg, args.node).push([Path(p) for p in args.sources], args.dest)
    return 0


def cmd_pull(cfg: Config, args) -> int:
    Node(cfg, args.node).pull(args.sources, Path(args.dest))
    return 0


def cmd_ssh(cfg: Config, args) -> int:
    node = Node(cfg, args.node)
    node.require_running()
    port = node.machine.runtime()["ssh_port"]
    os.execvp("ssh", ["ssh", "-p", str(port), "-o", "StrictHostKeyChecking=no",
                      "-o", "UserKnownHostsFile=/dev/null", "root@127.0.0.1", *args.command])
    return 1


# --- Tests and benchmarks ---------------------------------------------------

def cmd_capture(cfg: Config, args) -> int:
    if args.list:
        for item in capture.list_captures(cfg):
            print(f"{item['name']:<28} build {item['build']:<36} {item['reason']}")
        return 0
    node = Node(cfg, args.node)
    path = capture.capture(node, args.reason, resume=args.resume)
    state = "continues" if args.resume else "is stopped (use 'mxh down -f' to stop the node)"
    print(f"mxh: capture {path}; the guest {state}")
    return 0


def cmd_inspect(cfg: Config, args) -> int:
    cap = inspect.Capture(cfg, capture.resolve(cfg, args.capture))
    if args.timeline:
        print(cap.timeline(last=args.last, cpu=args.cpu, match=args.match))
        return 0
    if args.process is None:
        print(inspect.report(cap))
        return 0
    sysroot = None
    if args.process == "kernel":
        program, core = cap.kernel_file(), cap.kernel_core()
    else:
        sysroot = cap.destdir()
        proc = cap.find(args.process)
        program, core = cap.program_file(proc["name"]), cap.process_core(proc)
        if program is None:
            print(f"mxh: no program file with symbols for '{proc['name']}'", file=sys.stderr)
    if args.ex:
        print(inspect.run_gdb(program, core, commands=args.ex, sysroot=sysroot), end="")
    else:
        inspect.run_gdb(program, core, interactive=True, sysroot=sysroot)
    return 0


def cmd_core(cfg: Config, args) -> int:
    minix_core = core.MinixCore(args.core.resolve())
    print(f"mxh: {minix_core.summary()}", file=sys.stderr)
    out = args.core.resolve().with_name(args.core.name + ".gdb")
    minix_core.write_gdb_core(out)
    arch = "amd64" if minix_core.elf64 else "i386"
    sysroot = args.sysroot
    if sysroot is None:
        # The installed tree of the build: SMP if there is one.
        for smp in (True, False):
            path = build.obj_dir(cfg, arch, smp) / f"destdir.{arch}"
            if path.is_dir():
                sysroot = path
                break
    program = args.program
    if program is None and sysroot is not None and minix_core.command:
        program = core.find_program(sysroot, minix_core.command)
    if program is None:
        print(f"mxh: no program file for '{minix_core.command}': give --program",
              file=sys.stderr)
    if args.ex:
        print(inspect.run_gdb(program, out, commands=args.ex, sysroot=sysroot), end="")
    else:
        inspect.run_gdb(program, out, interactive=True, sysroot=sysroot)
    return 0


def cmd_revive(cfg: Config, args) -> int:
    path = capture.resolve(cfg, args.capture)
    # UNIX socket paths must be short: use the runtime directory of the nodes.
    run_dir = Path(tempfile.mkdtemp(prefix="revive-", dir=run_root(cfg)))
    proc, port = capture.revive(cfg, path, run_dir, gui=args.gui)
    kernel = build.resolve(cfg, capture.manifest(path)["build"]) / "kernel"
    print(f"mxh: the machine of {path.name} is loaded and stopped (QEMU PID {proc.pid}).\n"
          f"     Connect: gdb {kernel} -ex 'target remote 127.0.0.1:{port}'\n"
          f"     Files and QMP socket: {run_dir}\n"
          f"     Press Ctrl-C here to stop the machine.", flush=True)
    signal.signal(signal.SIGTERM, lambda *_: proc.terminate())
    try:
        return proc.wait()
    except KeyboardInterrupt:
        proc.terminate()
        proc.wait()
        return 0


def cmd_test(cfg: Config, args) -> int:
    if args.suite in suites.HOST_SUITES:
        return 0 if suites.run_host_suite(cfg, args.suite) == 0 else 1
    node = Node(cfg, args.node)
    node.require_running()
    try:
        return 0 if suites.run_tests(cfg, node, args.suite, args.only)[0] == 0 else 1
    except TimeoutError as err:
        # The guest does not answer: keep its state for 'mxh inspect'.
        raise HarnessError(f"{err}; {capture.capture_on_failure(node, f'test {args.suite}: {err}')}")


def cmd_check(cfg: Config, args) -> int:
    names = args.suites.split(",") if args.suites else check.DEFAULT_SUITES
    jobs = check.make_jobs(cfg, names, check.load_times(cfg))
    if args.nodes:
        pool = [Node(cfg, name).name for name in args.nodes.split(",")]
        pool = [name for name in pool if not Node(cfg, name).machine.running()]
    else:
        # The first nodes are for the work of the user. A node that exists
        # can be the work of a user or of another session: use only the
        # nodes that do not exist.
        pool = [f"node{i}" for i in range(check.FIRST_POOL_NODE, MAX_NODES + 1)
                if not Node(cfg, f"node{i}").exists()]
    cpus = args.cpus or 1
    parallel = min(len(jobs), len(pool), args.jobs or max(1, cfg.jobs // cpus))
    if parallel == 0:
        raise HarnessError("no free node for the check: stop a node, or use --nodes")
    print(f"mxh: {len(jobs)} jobs on {parallel} nodes ({', '.join(pool[:parallel])})",
          flush=True)
    start = time.monotonic()
    check.Runner(cfg, args.build, args.cpus, args.memory, pool[:parallel],
                 args.boot_opt).run(jobs)
    check.save_times(cfg, jobs)
    print(check.report(jobs, time.monotonic() - start))
    return 0 if all(job.status == 0 for job in jobs) else 1


def cmd_bench(cfg: Config, args) -> int:
    if args.action == "list":
        for path in sorted(cfg.bench.glob("*.json")) if cfg.bench.is_dir() else []:
            print(path.name)
        return 0
    if args.action == "compare":
        if len(args.results) != 2:
            raise HarnessError("use 'mxh bench compare BASE NEW'")
        print(suites.compare_bench(*(suites.load_bench(cfg, r) for r in args.results)))
        return 0
    node = Node(cfg, args.node)
    suites.run_bench(cfg, node, args.repeat, args.label, args.boot)
    return 0


# --- File systems -----------------------------------------------------------

def _open_fs(cfg: Config, target: str, part: str) -> tuple[mfs.Image, mfs.MinixFS | ufs.UfsFS]:
    """Open the file system (MFS or UFS) of a node disk, a build snapshot or an
    image file."""
    if Path(target).is_file():
        path = Path(target)
    elif target.startswith("build:"):
        path = build.resolve(cfg, target[6:] or None) / build.DISK_IMAGE
    else:
        node = Node(cfg, target)
        node.info()
        if node.machine.running():
            print(f"mxh: warning: {node.name} runs; the data can be inconsistent",
                  file=sys.stderr)
        path = node.disk
    image = mfs.open_image(path)
    partition = mfs.find_partition(image, part)
    if ufs.probe(image, partition.offset):
        return image, ufs.UfsFS(image, partition.offset)
    return image, mfs.MinixFS(image, partition.offset)


def _mode_string(mode: int) -> str:
    return stat.filemode(mode)


def cmd_fs(cfg: Config, args) -> int:
    image, fs = _open_fs(cfg, args.target, args.part)
    try:
        inode = fs.resolve(args.path)
        if args.action == "ls":
            entries = fs.readdir(inode) if inode.is_dir else [(args.path, inode.number)]
            for name, number in sorted(entries):
                child = fs.inode(number)
                when = time.strftime("%Y-%m-%d %H:%M", time.gmtime(child.mtime))
                print(f"{_mode_string(child.mode)} {child.nlinks:3} {child.uid:5} "
                      f"{child.gid:5} {child.size:10} {when} {name}")
        elif args.action == "cat":
            sys.stdout.buffer.write(fs.read(inode, 0, inode.size))
        elif args.action == "get":
            _copy_out(fs, inode, Path(args.dest) / Path(args.path.rstrip("/") or "root").name)
    except FileNotFoundError:
        raise HarnessError(f"{args.path}: no such file") from None
    finally:
        image.close()
    return 0


def _copy_out(fs: mfs.MinixFS | ufs.UfsFS, inode: mfs.Inode, dest: Path) -> None:
    if inode.is_dir:
        dest.mkdir(parents=True, exist_ok=True)
        for name, number in fs.readdir(inode):
            if name not in (".", ".."):
                _copy_out(fs, fs.inode(number), dest / name)
    elif stat.S_ISLNK(inode.mode):
        dest.unlink(missing_ok=True)
        dest.symlink_to(fs.readlink(inode))
    elif stat.S_ISREG(inode.mode):
        dest.write_bytes(fs.read(inode, 0, inode.size))
        dest.chmod(stat.S_IMODE(inode.mode) & 0o777)


def cmd_mount(cfg: Config, args) -> int:
    mountpoint = Path(args.mountpoint)
    mountpoint.mkdir(parents=True, exist_ok=True)
    image, fs = _open_fs(cfg, args.target, args.part)
    server = fuse.FuseServer(fs, str(mountpoint.resolve()), f"mxh-{args.target}-{args.part}")
    print(f"mxh: mounted {args.target} {args.part} read-only on {mountpoint}")
    if args.background:
        if os.fork():
            server.close()
            return 0
        os.setsid()
        devnull = os.open(os.devnull, os.O_RDWR)
        for fd in (0, 1, 2):
            os.dup2(devnull, fd)
    else:
        print("mxh: type Ctrl-C or run 'mxh umount' to unmount")
    try:
        server.serve()
    except KeyboardInterrupt:
        fuse.unmount(str(mountpoint.resolve()))
    finally:
        server.close()
        image.close()
    return 0


def cmd_umount(cfg: Config, args) -> int:
    fuse.unmount(str(Path(args.mountpoint).resolve()))
    return 0


# --- Parser -----------------------------------------------------------------

def parser() -> argparse.ArgumentParser:
    top = argparse.ArgumentParser(
        prog="mxh", description="Build, run, test and benchmark MINIX in QEMU.",
        epilog="See harness/README.md for the full instructions.")
    sub = top.add_subparsers(dest="subcommand", required=True, metavar="COMMAND")

    def add(name, func, help_text):
        p = sub.add_parser(name, help=help_text, description=help_text)
        p.set_defaults(func=func)
        return p

    node_names = f"node1 to node{MAX_NODES} (or 1 to {MAX_NODES})"

    p = add("build", cmd_build, "Build MINIX and the disk image in the build container.")
    p.add_argument("action", nargs="?", choices=["run", "list", "shell", "usb", "qcow2", "netboot",
                                                "packages", "ports"],
                   default="run",
                   help="run: build (default); list: show snapshots; shell: open the "
                        "container; usb: make a USB image from the last build "
                        "(.mxh/usb, root file system in RAM, GRUB); qcow2: build and make a "
                        "writable disk image with GRUB (.mxh/qcow2; with --image-only "
                        "from the last build); "
                        "netboot: make the "
                        "files of the network boot from the last build and the iPXE "
                        "loader (.mxh/netboot); packages: make the packages that "
                        "changed from the last build (.mxh/packages); ports: build the ports of "
                        "minix/ports (meson and autoconf packages) with the last amd64 "
                        "build into .mxh/ports/stage and .mxh/ports/ports.tgz")
    p.add_argument("--port", action="append", metavar="NAME",
                   help="ports: build only this port and its dependencies (repeat as "
                        "needed; default: all ports)")
    p.add_argument("--url", metavar="URL",
                   help="netboot: the address of the web server of the host that gives "
                        ".mxh/netboot (for example http://192.168.0.10:8770/)")
    p.add_argument("--x11", action="store_true",
                   help="also build X11 (clones the xsrc repository to .mxh/xsrc)")
    p.add_argument("--interface", choices=["new", "same"],
                   help="packages: the message headers changed; new: a message changed "
                        "(a new interface number), same: only new messages "
                        "(distrib/packages/interface)")
    p.add_argument("--with-ports", action="store_true",
                   help="packages: also a package of each port that 'mxh build ports' "
                        "built; its files replace those of the sets")
    p.add_argument("--with-freebsd", action="store_true",
                   help="packages: also the package freebsd-runtime, the FreeBSD run time "
                        "in /compat/freebsd with the command freebsd-pkg")
    p.add_argument("--no-zfs", dest="zfs", action="store_false",
                   help="run, qcow2: leave out ZFS (its programs and the service), for a "
                        "faster build")
    p.add_argument("--image-only", action="store_true",
                   help="run, qcow2: make only the disk image from the last build")
    p.add_argument("--prebuilt", metavar="URL", nargs="?", const=prebuilt.DEFAULT_URL,
                   help="build on the packages of the newest published release whose "
                        "commit is in the history (default URL: the CI computer), if only "
                        "the kernel and the services changed after it; else a full build")
    p.add_argument("--full", action="store_true",
                   help="run: go through all directories, also if only the kernel and "
                        "the services changed")
    p.add_argument("--sets", metavar="SETS",
                   help="usb, qcow2, netboot: the distribution sets of the root file system, separated "
                        "by spaces (default: minix-base minix-comp, and the X11 sets "
                        "with --x11)")
    p.add_argument("--from-packages", action="store_true",
                   help="usb, qcow2, netboot: take the files of the image from the packages of "
                        "'mxh build packages' (with the database of pkg) in place of the "
                        "sets; qcow2 needs --image-only")
    p.add_argument("--overlay", metavar="DIR", type=Path,
                   help="usb, netboot: copy the files of DIR into the root file system, with "
                        "their modes and the owner root (for example SSH keys that "
                        "are not in the repository)")
    p.add_argument("--arch", choices=["i386", "amd64"], default="i386",
                   help="amd64: build the amd64 port; its snapshots are 'latest-amd64'")
    p.add_argument("--smp", action="store_true",
                   help="build the kernel and the servers for SMP, in a separate object "
                        "directory; the snapshots are 'latest-smp'")
    p.add_argument("--checks-only", action="store_true",
                   help="amd64: build only the kernel, the boot modules and the check "
                        "programs of the amd64-boot and amd64-init suites")

    p = add("share", cmd_share,
            "Make images for people from the last amd64 SMP build of this checkout, "
            "keep them in the image directory, and boot them. For a build of master "
            "that boots, the link to the latest image moves to the new image.")
    p.add_argument("kinds", nargs="*", metavar="KIND",
                   help="qcow2 (disk image) or usb (USB image); default: both")

    p = add("publish", cmd_publish,
            "Publish packages as a signed release in a directory that a web server "
            "gives to the network (docs/packaging.md, \"Hosting\"), or make a "
            "signing key.")
    p.add_argument("--to", metavar="DIR",
                   help="the directory of the releases; the release goes to DIR/ARCH")
    p.add_argument("--key", metavar="FILE", help="the RSA key that signs the catalogue")
    p.add_argument("--from", dest="source", metavar="DIR",
                   help="the packages (default: those of 'mxh build packages' of amd64 SMP)")
    p.add_argument("--arch", default="amd64", choices=sorted(packages.ABI))
    p.add_argument("--release", help="the name of the release (default: the UTC time)")
    p.add_argument("--keep", type=int, default=packages.KEEP_RELEASES,
                   help=f"the number of releases that stay (default "
                        f"{packages.KEEP_RELEASES})")
    p.add_argument("--jenkins", metavar="URL",
                   help="publish the packages of the last stable build of master of the "
                        "Jenkins job, if the latest release does not have them")
    p.add_argument("--job", default="minix-cs", help="the Jenkins job (default: minix-cs)")
    p.add_argument("--make-key", metavar="FILE",
                   help="make an RSA key FILE and its public key FILE.pub, and show the "
                        "fingerprint file for the systems")

    p = add("up", cmd_up, "Create and start nodes. Wait until each node is ready.")
    p.add_argument("nodes", nargs="*", help=f"{node_names}; default: node1")
    p.add_argument("-n", "--count", type=int, default=1, choices=range(1, MAX_NODES + 1),
                   help="start node1 to nodeN, if you give no node names")
    p.add_argument("--build", help="build snapshot for new nodes (default: latest)")
    p.add_argument("--fresh", action="store_true", help="discard the node disk first")
    p.add_argument("--gui", action="store_true", help="show the VGA screen in a window")
    p.add_argument("--share", metavar="DIR",
                   help="mount this host directory on /mnt/host with virtiofs "
                        "(kept for the node; use --share '' to remove it)")
    p.add_argument("--cpus", type=int, metavar="N",
                   help="number of CPUs of the node (kept for the node; 0: the default, "
                        "2 for an SMP build and 1 for the other builds)")
    p.add_argument("--memory", type=int, metavar="MB",
                   help="memory of the node in MB (kept for the node; 0: the default, "
                        "MXH_MEMORY_MB or 1024)")
    p.add_argument("--ktrace", metavar="CLASSES",
                   help="kernel event trace: " + ", ".join(ktrace.CLASSES) + " or all, "
                        "with commas (kept for the node; use --ktrace '' to stop it); "
                        "see 'mxh inspect --timeline'")
    p.add_argument("--boot-opt", action="append", metavar="NAME=VALUE",
                   help="add a boot option for the kernel, for example no_tickless=1 "
                        "(repeat as needed; kept for the node; use --boot-opt '' to "
                        "remove them)")
    p.add_argument("--root-bus", choices=("virtio", "nvme"),
                   help="the bus of the system disk: virtio (the default) or nvme, an "
                        "NVM Express controller (kept for the node)")
    p.add_argument("--no-wait", action="store_true", help="do not wait for the agent")
    p.add_argument("--qemu-arg", action="append", default=[], metavar="ARG",
                   help="add an argument to the QEMU command (repeat as needed)")

    for name, func, text in [("down", cmd_down, "Stop nodes (shut down, then power off)."),
                             ("destroy", cmd_destroy, "Stop nodes and delete their disks.")]:
        p = add(name, func, text)
        p.add_argument("nodes", nargs="*", help=f"{node_names}; default: node1")
        p.add_argument("-a", "--all", action="store_true", help="all nodes")
        if name == "down":
            p.add_argument("-f", "--force", action="store_true", help="power off at once")

    p = add("restart", cmd_restart, "Stop and start nodes.")
    p.add_argument("nodes", nargs="*", help=f"{node_names}; default: node1")
    p.add_argument("-f", "--force", action="store_true", help="power off at once")

    add("status", cmd_status, "Show the nodes.")

    p = add("console", cmd_console, "Connect to the system console (tty00) of a node.")
    p.add_argument("node", nargs="?", default="node1")

    p = add("screenshot", cmd_screenshot, "Write the VGA screen of a node to a PNG file.")
    p.add_argument("node", nargs="?", default="node1")
    p.add_argument("file", nargs="?", help="output file (default: NODE-screen.png)")
    p.add_argument("--fb", action="store_true",
                   help="the /dev/fb0 screen (Bochs display), not the VGA screen")

    p = add("exec", cmd_exec, "Run a shell command on a node. Use '-' to read it from stdin.")
    p.add_argument("node")
    p.add_argument("--timeout", type=float, default=600,
                   help="kill the command after this many seconds (0: no limit)")
    p.add_argument("command", nargs="*", help="command; put it after '--'")

    p = add("push", cmd_push, "Copy host files to a guest directory.")
    p.add_argument("node")
    p.add_argument("sources", nargs="+")
    p.add_argument("dest")

    p = add("pull", cmd_pull, "Copy guest files to a host directory.")
    p.add_argument("node")
    p.add_argument("sources", nargs="+")
    p.add_argument("dest")

    p = add("ssh", cmd_ssh, "Connect with SSH (the guest must run sshd).")
    p.add_argument("node")
    p.add_argument("command", nargs="*", help="command; put it after '--'")

    p = add("test", cmd_test, "Run a test suite on a node.")
    p.add_argument("node", nargs="?", default="node1")
    p.add_argument("--suite", default="smoke", choices=list(suites.SUITES),
                   help="; ".join(f"{k}: {v}" for k, v in suites.SUITES.items()))
    p.add_argument("--only", help="posix suite: test numbers, for example '1 2 74'")

    p = add("check", cmd_check,
            "Run suites in parallel, each on its own new node, and show the results.")
    p.add_argument("--build", help="the build of the nodes (default: the latest)")
    p.add_argument("--suites", help="suites separated by commas "
                   f"(default: {','.join(check.DEFAULT_SUITES)})")
    p.add_argument("--cpus", type=int, help="the CPUs of each node")
    p.add_argument("--memory", type=int, help="the memory of each node in MB")
    p.add_argument("--jobs", type=int,
                   help="the most nodes at the same time (default: host CPUs / node CPUs)")
    p.add_argument("--nodes", help="the nodes to use, separated by commas "
                   "(default: the nodes from node4 that do not exist)")
    p.add_argument("--boot-opt", action="append", metavar="NAME=VALUE",
                   help="add a boot option for the kernel of each node (repeat as needed)")

    p = add("capture", cmd_capture,
            "Stop a node and save its memory, registers, machine state and disks.")
    p.add_argument("node", nargs="?", default="node1")
    p.add_argument("--reason", default="manual capture", help="a note for the capture")
    p.add_argument("--resume", action="store_true", help="let the guest continue after")
    p.add_argument("--list", action="store_true", help="show the captures")

    p = add("inspect", cmd_inspect,
            "Show the processes of a capture, or examine a process with GDB.")
    p.add_argument("capture", nargs="?", help="capture name or directory (default: latest)")
    p.add_argument("process", nargs="?",
                   help="process name or endpoint, or 'kernel': open GDB on it")
    p.add_argument("--ex", action="append", metavar="COMMAND",
                   help="run this GDB command and exit (repeat as needed)")
    p.add_argument("--timeline", action="store_true",
                   help="show the kernel event trace of all CPUs in time order "
                        "(the node must run with 'mxh up --ktrace')")
    p.add_argument("--last", type=int, default=100, metavar="N",
                   help="with --timeline: show the last N events (default 100)")
    p.add_argument("--cpu", type=int, metavar="N", help="with --timeline: only CPU N")
    p.add_argument("--match", metavar="TEXT",
                   help="with --timeline: only events whose text has TEXT")

    p = add("core", cmd_core,
            "Open GDB on a core file of a MINIX process (pull it from the node first).")
    p.add_argument("core", type=Path, help="the core file on the host")
    p.add_argument("--program", type=Path, metavar="FILE",
                   help="the program file (default: the command of the core, "
                        "in the installed tree of the build)")
    p.add_argument("--sysroot", type=Path, metavar="DIR",
                   help="the tree for the shared libraries (default: the installed "
                        "tree of the latest build of the architecture)")
    p.add_argument("--ex", action="append", metavar="COMMAND",
                   help="run this GDB command and exit (repeat as needed)")

    p = add("revive", cmd_revive,
            "Start a stopped machine from a capture, with a GDB server.")
    p.add_argument("capture", nargs="?", help="capture name or directory (default: latest)")
    p.add_argument("--gui", action="store_true", help="show the VGA screen in a window")

    p = add("bench", cmd_bench, "Run benchmarks, or show and compare results.")
    p.add_argument("action", nargs="?", choices=["run", "list", "compare"], default="run")
    p.add_argument("results", nargs="*", help="compare: two result names")
    p.add_argument("--node", default="node1")
    p.add_argument("--repeat", type=int, default=3)
    p.add_argument("--label", default="", help="a word for the result file name")
    p.add_argument("--boot", action="store_true", help="also measure the boot time")

    p = add("fs", cmd_fs, "Read the MINIX file system of a node disk or image (read-only).")
    p.add_argument("action", choices=["ls", "cat", "get"])
    p.add_argument("target", help="node name, build:[SNAPSHOT], or an image file")
    p.add_argument("path", help="absolute path in the file system")
    p.add_argument("dest", nargs="?", default=".", help="get: host directory")
    p.add_argument("--part", default="root", help="root, usr, home or 0-3")

    p = add("mount", cmd_mount, "Mount a MINIX file system with FUSE (read-only, no root).")
    p.add_argument("target", help="node name, build:[SNAPSHOT], or an image file")
    p.add_argument("mountpoint")
    p.add_argument("--part", default="usr", help="root, usr, home or 0-3")
    p.add_argument("-b", "--background", action="store_true", help="serve in the background")

    p = add("umount", cmd_umount, "Unmount a FUSE mount of mxh.")
    p.add_argument("mountpoint")
    return top


def main(argv: list[str] | None = None) -> int:
    args = parser().parse_args(argv)
    if args.subcommand in ("exec", "ssh") and args.command[:1] == ["--"]:
        args.command = args.command[1:]
    try:
        if not shutil.which("qemu-system-i386") and args.func not in (cmd_build, cmd_fs, cmd_inspect):
            raise HarnessError("qemu-system-i386 is missing: install QEMU")
        return args.func(config.load(), args)
    except (HarnessError, TimeoutError) as err:
        print(f"mxh: {err}", file=sys.stderr)
        return 2
    except KeyboardInterrupt:
        return 130
