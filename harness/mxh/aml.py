"""A small encoder of ACPI Machine Language (AML) for test tables.

The harness gives QEMU more ACPI tables with `-acpitable`, for example a
battery that QEMU does not have. This module encodes the few AML terms
that such tables use, so that the host needs no ASL compiler (iasl). The
encoding is that of the ACPI specification, chapter "ACPI Machine Language
(AML) Specification".
"""

from __future__ import annotations

ZERO_OP = 0x00
ONE_OP = 0x01
NAME_OP = 0x08
BYTE_PREFIX = 0x0A
WORD_PREFIX = 0x0B
DWORD_PREFIX = 0x0C
STRING_PREFIX = 0x0D
QWORD_PREFIX = 0x0E
SCOPE_OP = 0x10
PACKAGE_OP = 0x12
METHOD_OP = 0x14
RETURN_OP = 0xA4
EXT_OP_PREFIX = 0x5B
DEVICE_OP = 0x82


def pkg_length(body_len: int) -> bytes:
    """Encode the PkgLength of a body of BODY_LEN bytes.

    The length includes the bytes of the PkgLength itself.
    """
    if body_len + 1 < 0x40:
        return bytes([body_len + 1])
    for extra in (1, 2, 3):
        total = body_len + 1 + extra
        if total < 1 << (4 + 8 * extra):
            out = [(extra << 6) | (total & 0x0F)]
            out += [(total >> (4 + 8 * i)) & 0xFF for i in range(extra)]
            return bytes(out)
    raise ValueError("AML package too large")


def name_seg(name: str) -> bytes:
    """Encode a NameSeg: four characters, padded with '_'."""
    if not 1 <= len(name) <= 4:
        raise ValueError(f"bad AML name {name!r}")
    return name.ljust(4, "_").encode("ascii")


def name_string(path: str) -> bytes:
    r"""Encode a NameString such as '\_SB' or 'BAT0'."""
    out = b""
    if path.startswith("\\"):
        out, path = b"\\", path[1:]
    segs = [s for s in path.split(".") if s]
    if len(segs) == 1:
        return out + name_seg(segs[0])
    if len(segs) == 2:
        return out + b"\x2E" + b"".join(name_seg(s) for s in segs)
    return out + b"\x2F" + bytes([len(segs)]) + b"".join(name_seg(s) for s in segs)


def integer(value: int) -> bytes:
    """Encode an integer with the shortest form."""
    if value == 0:
        return bytes([ZERO_OP])
    if value == 1:
        return bytes([ONE_OP])
    if value < 0x100:
        return bytes([BYTE_PREFIX, value])
    if value < 0x10000:
        return bytes([WORD_PREFIX]) + value.to_bytes(2, "little")
    if value < 0x100000000:
        return bytes([DWORD_PREFIX]) + value.to_bytes(4, "little")
    return bytes([QWORD_PREFIX]) + value.to_bytes(8, "little")


def string(text: str) -> bytes:
    return bytes([STRING_PREFIX]) + text.encode("ascii") + b"\x00"


def eisa_id(text: str) -> bytes:
    """Encode an EISA ID such as 'PNP0C0A' as a compressed integer."""
    if len(text) != 7:
        raise ValueError(f"bad EISA ID {text!r}")
    letters = [ord(c) - 0x40 for c in text[:3]]
    value = (letters[0] << 26) | (letters[1] << 21) | (letters[2] << 16) | int(text[3:], 16)
    # The ID is stored big-endian in a DWord.
    return integer(int.from_bytes(value.to_bytes(4, "big"), "little"))


def data(value: int | str | list) -> bytes:
    """Encode an integer, a string or a list (a package)."""
    if isinstance(value, bool):
        value = int(value)
    if isinstance(value, int):
        return integer(value)
    if isinstance(value, str):
        return string(value)
    return package(value)


def package(elements: list) -> bytes:
    body = bytes([len(elements)]) + b"".join(data(e) for e in elements)
    return bytes([PACKAGE_OP]) + pkg_length(len(body)) + body


def name(seg: str, value: bytes) -> bytes:
    """Name(SEG, VALUE). VALUE is an encoded data object."""
    return bytes([NAME_OP]) + name_seg(seg) + value


def method(seg: str, body: bytes, args: int = 0) -> bytes:
    """Method(SEG, ARGS, NotSerialized) { BODY }."""
    inner = name_seg(seg) + bytes([args & 7]) + body
    return bytes([METHOD_OP]) + pkg_length(len(inner)) + inner


def returns(value: bytes) -> bytes:
    """Return(VALUE). VALUE is an encoded term."""
    return bytes([RETURN_OP]) + value


def device(seg: str, *terms: bytes) -> bytes:
    inner = name_seg(seg) + b"".join(terms)
    return bytes([EXT_OP_PREFIX, DEVICE_OP]) + pkg_length(len(inner)) + inner


def scope(path: str, *terms: bytes) -> bytes:
    inner = name_string(path) + b"".join(terms)
    return bytes([SCOPE_OP]) + pkg_length(len(inner)) + inner


# Battery tables for the battery suite. The values agree with
# BATTERY_EXPECT in suites.py.

def _battery(seg: str, uid: int, sta: int, bif: list, bst: list) -> bytes:
    return device(seg,
                  name("_HID", eisa_id("PNP0C0A")),
                  name("_UID", integer(uid)),
                  method("_STA", returns(integer(sta))),
                  method("_BIF", returns(package(bif))),
                  method("_BST", returns(package(bst))))


def battery_ssdt_body() -> bytes:
    r"""The AML of an SSDT with two batteries, a missing one, and an adapter.

    BAT0 gives mA and mAh (11.4 V): full 3800 mAh, remaining 1900 mAh,
    discharges at 1000 mA. BAT1 gives mW and mWh: full 23000 mWh, remaining
    23000 mWh, idle. BAT2 is not present (_STA bit 4 clear). AC is off line.
    """
    bat0 = _battery("BAT0", 0, 0x1F,
                    [1, 4000, 3800, 1, 11400, 380, 190, 10, 10,
                     "MXH0", "0001", "LION", "MXH"],
                    [1, 1000, 1900, 11800])
    bat1 = _battery("BAT1", 1, 0x1F,
                    [0, 24000, 23000, 1, 11100, 2300, 1150, 10, 10,
                     "MXH1", "0002", "LION", "MXH"],
                    [0, 0, 23000, 12600])
    bat2 = _battery("BAT2", 2, 0x0F,
                    [0, 24000, 23000, 1, 11100, 2300, 1150, 10, 10,
                     "MXH2", "0003", "LION", "MXH"],
                    [0, 0, 0, 0])
    adapter = device("ADP0",
                     name("_HID", string("ACPI0003")),
                     method("_PSR", returns(integer(0))))
    return scope("\\_SB", bat0, bat1, bat2, adapter)
