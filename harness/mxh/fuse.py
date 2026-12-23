"""Mount an MFS or UFS file system read-only with FUSE, without root access.

The module speaks the FUSE kernel protocol (include/uapi/linux/fuse.h)
directly. fusermount3 (from the fuse3 package) does the privileged mount
and gives the /dev/fuse file descriptor to this process. Thus the harness
needs no FUSE library.

The server is single-threaded and read-only. Every request that changes the
file system gets EROFS from the kernel, because the mount option is "ro".
"""

import errno
import os
import socket
import stat
import struct
import subprocess

from .config import HarnessError
from .mfs import Inode, MinixFS
from .ufs import UfsFS

# Opcodes
LOOKUP, FORGET, GETATTR, READLINK = 1, 2, 3, 5
OPEN, READ, STATFS, RELEASE = 14, 15, 17, 18
INIT, OPENDIR, READDIR, RELEASEDIR = 26, 27, 28, 29
INTERRUPT, DESTROY, BATCH_FORGET = 36, 38, 42
NO_REPLY = {FORGET, BATCH_FORGET, INTERRUPT}

# The node ID of the root directory. The other node IDs are inode numbers.
FUSE_ROOT_ID = 1

KERNEL_MAJOR = 7
KERNEL_MINOR = 31
MAX_WRITE = 128 * 1024
BUFFER_SIZE = MAX_WRITE + 4096
CACHE_SECONDS = 1

_IN_HEADER = struct.Struct("<IIQQIIIHH")
_OUT_HEADER = struct.Struct("<IiQ")
_ATTR = struct.Struct("<QQQQQQIIIIIIIIII")
_READ_IN = struct.Struct("<QQII")


def _dirent_type(mode: int) -> int:
    return stat.S_IFMT(mode) >> 12


class FuseServer:
    def __init__(self, fs: MinixFS | UfsFS, mountpoint: str, fsname: str):
        self.fs = fs
        self.mountpoint = mountpoint
        self.fd = self._mount(fsname)

    def _mount(self, fsname: str) -> int:
        """Let fusermount3 mount the file system and return the /dev/fuse descriptor."""
        ours, theirs = socket.socketpair(socket.AF_UNIX, socket.SOCK_STREAM)
        options = f"ro,nosuid,nodev,fsname={fsname},subtype=mfs"
        env = dict(os.environ, _FUSE_COMMFD=str(theirs.fileno()))
        try:
            proc = subprocess.run(["fusermount3", "-o", options, "--", self.mountpoint],
                                  env=env, pass_fds=[theirs.fileno()],
                                  capture_output=True, text=True)
        except FileNotFoundError:
            raise HarnessError("fusermount3 is missing: install the fuse3 package") from None
        finally:
            theirs.close()
        if proc.returncode != 0:
            ours.close()
            raise HarnessError(f"fusermount3 failed: {proc.stderr.strip()}")
        _, fds, _, _ = socket.recv_fds(ours, 1, 1)
        ours.close()
        if not fds:
            raise HarnessError("fusermount3 did not send the FUSE file descriptor")
        return fds[0]

    def _node_id(self, number: int) -> int:
        """The node ID of an inode. The root inode of UFS is 2, not 1."""
        return FUSE_ROOT_ID if number == self.fs.root else number

    def _attr(self, inode: Inode) -> bytes:
        blocks = (inode.size + 511) // 512
        return _ATTR.pack(self._node_id(inode.number), inode.size, blocks,
                          inode.atime & 0xFFFFFFFF, inode.mtime & 0xFFFFFFFF,
                          inode.ctime & 0xFFFFFFFF, 0, 0, 0,
                          inode.mode, inode.nlinks, inode.uid & 0xFFFF, inode.gid,
                          inode.rdev, self.fs.block_size, 0)

    def _entry(self, inode: Inode) -> bytes:
        head = struct.pack("<QQQQII", self._node_id(inode.number), 0, CACHE_SECONDS, CACHE_SECONDS, 0, 0)
        return head + self._attr(inode)

    # --- Request handlers. Each returns the reply body or raises OSError. ---

    def op_init(self, node: int, body: bytes) -> bytes:
        major, minor, readahead, _ = struct.unpack_from("<IIII", body)
        if major != KERNEL_MAJOR:
            raise OSError(errno.EPROTO, "unsupported FUSE major version")
        reply = struct.pack("<IIIIHHIIHHII", KERNEL_MAJOR, min(minor, KERNEL_MINOR),
                            readahead, 0, 16, 12, MAX_WRITE, 1, 32, 0, 0, 0)
        return reply.ljust(64, b"\0")

    def op_lookup(self, node: int, body: bytes) -> bytes:
        name = body.split(b"\0", 1)[0].decode(errors="surrogateescape")
        child = self.fs.lookup(self.fs.inode(node), name)
        if child is None:
            raise OSError(errno.ENOENT, name)
        return self._entry(child)

    def op_getattr(self, node: int, body: bytes) -> bytes:
        return struct.pack("<QII", CACHE_SECONDS, 0, 0) + self._attr(self.fs.inode(node))

    def op_readlink(self, node: int, body: bytes) -> bytes:
        return self.fs.readlink(self.fs.inode(node)).encode(errors="surrogateescape")

    def op_open(self, node: int, body: bytes) -> bytes:
        flags = struct.unpack_from("<I", body)[0]
        if flags & os.O_ACCMODE != os.O_RDONLY:
            raise OSError(errno.EROFS, "read-only file system")
        return struct.pack("<QII", 0, 0, 0)

    op_opendir = op_open

    def op_read(self, node: int, body: bytes) -> bytes:
        _, offset, size, _ = _READ_IN.unpack_from(body)
        return self.fs.read(self.fs.inode(node), offset, size)

    def op_readdir(self, node: int, body: bytes) -> bytes:
        _, offset, size, _ = _READ_IN.unpack_from(body)
        out = bytearray()
        entries = self.fs.readdir(self.fs.inode(node))
        for index in range(offset, len(entries)):
            name, number = entries[index]
            raw = name.encode(errors="surrogateescape")
            mode = self.fs.inode(number).mode
            record = struct.pack("<QQII", self._node_id(number), index + 1, len(raw), _dirent_type(mode)) + raw
            record += b"\0" * (-len(record) % 8)
            if len(out) + len(record) > size:
                break
            out += record
        return bytes(out)

    def op_statfs(self, node: int, body: bytes) -> bytes:
        blocks, free, inodes, free_inodes, bsize = self.fs.statfs()
        return struct.pack("<QQQQQIIII", blocks, free, free, inodes, free_inodes,
                           bsize, 60, bsize, 0).ljust(80, b"\0")

    def op_release(self, node: int, body: bytes) -> bytes:
        return b""

    op_releasedir = op_release
    op_destroy = op_release

    HANDLERS = {
        INIT: "op_init", LOOKUP: "op_lookup", GETATTR: "op_getattr",
        READLINK: "op_readlink", OPEN: "op_open", OPENDIR: "op_opendir",
        READ: "op_read", READDIR: "op_readdir", STATFS: "op_statfs",
        RELEASE: "op_release", RELEASEDIR: "op_releasedir", DESTROY: "op_destroy",
    }

    def _reply(self, unique: int, error: int, body: bytes = b"") -> None:
        try:
            os.write(self.fd, _OUT_HEADER.pack(_OUT_HEADER.size + len(body), -error, unique) + body)
        except OSError as err:
            if err.errno != errno.ENOENT:  # The request was interrupted.
                raise

    def serve(self) -> None:
        """Answer requests until the file system is unmounted."""
        while True:
            try:
                request = os.read(self.fd, BUFFER_SIZE)
            except OSError as err:
                if err.errno == errno.ENODEV:  # Unmounted.
                    return
                if err.errno == errno.EINTR:
                    continue
                raise
            _, opcode, unique, node, *_ = _IN_HEADER.unpack_from(request)
            if node == FUSE_ROOT_ID:
                node = self.fs.root
            body = request[_IN_HEADER.size:]
            if opcode in NO_REPLY:
                continue
            handler = self.HANDLERS.get(opcode)
            if handler is None:
                self._reply(unique, errno.ENOSYS)
                continue
            try:
                self._reply(unique, 0, getattr(self, handler)(node, body))
            except NotADirectoryError:
                self._reply(unique, errno.ENOTDIR)
            except OSError as err:
                self._reply(unique, err.errno or errno.EIO)
            except HarnessError:
                self._reply(unique, errno.EIO)
            if opcode == DESTROY:
                return

    def close(self) -> None:
        os.close(self.fd)


def unmount(mountpoint: str) -> None:
    proc = subprocess.run(["fusermount3", "-u", "--", mountpoint], capture_output=True, text=True)
    if proc.returncode != 0:
        raise HarnessError(f"fusermount3 -u failed: {proc.stderr.strip()}")
