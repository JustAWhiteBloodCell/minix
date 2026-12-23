"""The kernel event trace (minix/kernel/ktrace.h): classes, decoding, timeline.

The kernel keeps one ring of events for each CPU. A capture has the rings
in its memory; Capture.ktrace() reads them with GDB, and timeline() shows
the events of all CPUs in the order of their time stamps.
"""

import re
import struct
from dataclasses import dataclass
from pathlib import Path

from .config import HarnessError

ROOT = Path(__file__).resolve().parents[2]
KERNEL = ROOT / "minix/kernel"

# struct ktr_entry: u64 tsc, u32 type, int a, b, c, d, u32 pad.
ENTRY = struct.Struct("<QIiiiiI")


def _defines(path: Path, prefix: str) -> dict[str, int]:
    """Read '#define PREFIXNAME VALUE' lines (decimal or hexadecimal)."""
    out = {}
    for name, value in re.findall(rf"^#\s*define\s+{prefix}(\w+)\s+(0x[0-9a-fA-F]+|\d+)\b",
                                  path.read_text(), re.M):
        out[name] = int(value, 0)
    return out


CLASSES = {name.lower(): bit for name, bit in _defines(KERNEL / "ktrace.h", "KTRC_").items()}
EVENTS = {value: name for name, value in _defines(KERNEL / "ktrace.h", "KTR_EV_").items()}
ENTRIES = _defines(KERNEL / "ktrace.h", "KTR_")["ENTRIES"]
IPI_TASKS = _defines(KERNEL / "smp.c", "SCHED_IPI_")
RTS_FLAGS = _defines(KERNEL / "proc.h", "RTS_")
IPC_CALLS = {v: k for k, v in _defines(ROOT / "minix/include/minix/ipcconst.h", "").items()
             if k in ("SEND", "RECEIVE", "SENDREC", "NOTIFY", "SENDNB", "MINIX_KERNINFO", "REPLYREC",
                      "SENDA", "PARK", "UNPARK", "POOLRECV", "POOLSENDNB", "POOLREPLYREC")}
KERNEL_CALLS = {int(n): name for name, n in re.findall(
    r"#\s*define\s+SYS_(\w+)\s+\(KERNEL_CALL\s*\+\s*(\d+)\)",
    (ROOT / "minix/include/minix/com.h").read_text())}


def parse_mask(text: str) -> int:
    """Return the class mask of a list such as 'sched,ipi', 'all' or '0x1f'."""
    mask = 0
    for word in filter(None, (w.strip().lower() for w in text.split(","))):
        if word == "all":
            mask |= sum(CLASSES.values())
        elif word in CLASSES:
            mask |= CLASSES[word]
        else:
            try:
                mask |= int(word, 0)
            except ValueError:
                raise HarnessError(f"unknown ktrace class '{word}' (use "
                                   + ", ".join(list(CLASSES) + ["all"]) + ")") from None
    return mask


def mask_names(mask: int) -> str:
    return ",".join(name for name, bit in CLASSES.items() if mask & bit) or "-"


@dataclass
class Event:
    tsc: int
    cpu: int
    kind: str
    a: int
    b: int
    c: int
    d: int


def decode(rings: list[bytes], counts: list[int]) -> list[Event]:
    """Return the events of the rings, oldest first, for each CPU in turn.

    rings[cpu] is the raw ring of a CPU; counts[cpu] is the count of events
    that the CPU wrote. The ring keeps the last ENTRIES of them.
    """
    events = []
    for cpu, (raw, count) in enumerate(zip(rings, counts)):
        for seq in range(max(0, count - ENTRIES), count):
            tsc, kind, a, b, c, d, _ = ENTRY.unpack_from(raw, (seq % ENTRIES) * ENTRY.size)
            events.append(Event(tsc, cpu, EVENTS.get(kind, f"type{kind}"), a, b, c, d))
    return events


def _flags(value: int, flags: dict[str, int]) -> str:
    return "|".join(n for n, bit in flags.items() if value & bit) or "-"


def describe(e: Event, who, us) -> str:
    """Return the text of an event. who(endpoint) gives a process name;
    us(cycles) gives microseconds."""
    u = lambda v: v & 0xffffffff  # cycles are unsigned
    match e.kind:
        case "ENQUEUE":
            return f"{who(e.a)} on the run queue of CPU {e.b}, priority {e.c}"
        case "DEQUEUE":
            return f"{who(e.a)} off the run queue of CPU {e.b} ({_flags(e.c, RTS_FLAGS)})"
        case "SWITCH":
            return f"return to {who(e.a)}"
        case "PUSH":
            return f"{who(e.a)} goes to idle CPU {e.b}, priority {e.c}"
        case "IDLE":
            return "halt"
        case "WAKE":
            return "wake from halt" if e.a else "interrupt in the kernel"
        case "IPI_SEND":
            if e.b:
                return f"IPI to CPU {e.a}: {_flags(e.b, IPI_TASKS)} {who(e.c)}"
            return f"IPI to CPU {e.a}: schedule"
        case "IPI_DONE":
            return f"CPU {e.a} did the request in {us(u(e.b)):.1f} us"
        case "IPI_TASK":
            return f"do request {_flags(e.a, IPI_TASKS)} {who(e.b)}"
        case "IPI_RECV":
            return f"schedule IPI, current {who(e.a)}"
        case "LOCK":
            return f"kernel lock after {us(u(e.a)):.1f} us, for {who(e.b)}"
        case "HOLD":
            return (f"kernel lock held {us(u(e.a)):.2f} us: entry {us(u(e.b)):.2f}, "
                    f"do_ipc {us(u(e.c)):.2f}, pick and prepare {us(u(e.d)):.2f}")
        case "RTS_SET":
            return f"{who(e.a)} +{_flags(e.b, RTS_FLAGS)} = {_flags(e.c, RTS_FLAGS)}"
        case "RTS_UNSET":
            return f"{who(e.a)} -{_flags(e.b, RTS_FLAGS)} = {_flags(e.c, RTS_FLAGS)}"
        case "IPC":
            return f"{who(e.b)} {IPC_CALLS.get(e.a, e.a)} {who(e.c)}"
        case "KCALL":
            return (f"{who(e.b)} kernel call {KERNEL_CALLS.get(e.a, e.a)}"
                    f"{' (shared mode)' if e.c else ''}")
        case "FAST":
            return (f"{IPC_CALLS.get(e.a, e.a)}: "
                    f"{'fast path' if e.b else 'slow path'}")
    return f"{e.kind} {e.a} {e.b} {e.c} {e.d}"


def timeline(events: list[Event], tsc_per_ms: int, who, last: int = 100,
             cpu: int | None = None, match: str | None = None) -> str:
    """Show the last events of all CPUs, in time order. The time is in
    microseconds before the last event."""
    if cpu is not None:
        events = [e for e in events if e.cpu == cpu]
    events = sorted(events, key=lambda e: e.tsc)
    if not events:
        return "no events (start the node with 'mxh up --ktrace CLASSES')"
    us = lambda cycles: cycles * 1000.0 / tsc_per_ms
    end = events[-1].tsc
    lines = []
    for e in events:
        text = describe(e, who, us)
        if match and match not in text:
            continue
        lines.append(f"{-us(end - e.tsc):12.1f}  cpu{e.cpu}  {e.kind:<9} {text}")
    return "\n".join(lines[-last:])
