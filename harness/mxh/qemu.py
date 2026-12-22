"""Start QEMU without io_uring.

QEMU 10.2 waits for events with io_uring when the kernel has it. A request to
a disk image that a vCPU thread makes can then stay in the queue until a
different event wakes the main loop: a node or its firmware waits for the disk
and seems to hang (https://gitlab.com/qemu-project/qemu/-/work_items/4581 has
the same fault with a TPM). QEMU uses epoll when io_uring_setup(2) fails.

This file is also the program that does it: 'python3 qemu.py COMMAND...' adds a
filter for system calls to its own process and becomes the command.
"""

import ctypes
import errno
import os
import sys

SYS_IO_URING_SETUP = 425  # the same number on all architectures

PR_SET_SECCOMP = 22
PR_SET_NO_NEW_PRIVS = 38
SECCOMP_MODE_FILTER = 2
SECCOMP_RET_ERRNO = 0x00050000
SECCOMP_RET_ALLOW = 0x7FFF0000
BPF_LOAD_WORD = 0x20       # load the number of the system call
BPF_JUMP_IF_EQUAL = 0x15
BPF_RETURN = 0x06


class _Instruction(ctypes.Structure):
    _fields_ = [("code", ctypes.c_ushort), ("jt", ctypes.c_ubyte),
                ("jf", ctypes.c_ubyte), ("k", ctypes.c_uint32)]


class _Program(ctypes.Structure):
    _fields_ = [("len", ctypes.c_ushort), ("filter", ctypes.POINTER(_Instruction))]


def command(cmd: list[str]) -> list[str]:
    """The command that runs cmd without io_uring, in the same process.

    -I: this directory has modules with the names of modules of Python."""
    return [sys.executable, "-I", os.path.abspath(__file__), *cmd]


def deny_io_uring() -> None:
    """Let io_uring_setup(2) fail with EPERM in this process and its children."""
    code = (_Instruction * 4)(
        _Instruction(BPF_LOAD_WORD, 0, 0, 0),
        _Instruction(BPF_JUMP_IF_EQUAL, 0, 1, SYS_IO_URING_SETUP),
        _Instruction(BPF_RETURN, 0, 0, SECCOMP_RET_ERRNO | errno.EPERM),
        _Instruction(BPF_RETURN, 0, 0, SECCOMP_RET_ALLOW))
    program = _Program(len(code), code)
    libc = ctypes.CDLL(None, use_errno=True)
    if (libc.prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0 or
            libc.prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, ctypes.byref(program), 0, 0) != 0):
        raise OSError(ctypes.get_errno(), "cannot add the filter for system calls")


if __name__ == "__main__":
    try:
        deny_io_uring()
    except OSError as error:
        print(f"mxh: QEMU runs with io_uring: {error}", file=sys.stderr)
    os.execvp(sys.argv[1], sys.argv[1:])
