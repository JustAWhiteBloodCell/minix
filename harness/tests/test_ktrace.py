"""Test the decoder and the timeline of the kernel event trace (ktrace.py)."""

import unittest

from mxh import ktrace
from mxh.config import HarnessError

EV = {name: value for value, name in ktrace.EVENTS.items()}


def ring(entries: dict[int, tuple]) -> bytes:
    """Make a raw ring: slot -> (tsc, type, a, b, c, d)."""
    raw = bytearray(ktrace.ENTRIES * ktrace.ENTRY.size)
    for slot, (tsc, kind, a, b, c, d) in entries.items():
        ktrace.ENTRY.pack_into(raw, slot * ktrace.ENTRY.size, tsc, kind, a, b, c, d, 0)
    return bytes(raw)


class KtraceTest(unittest.TestCase):
    def test_entry_size(self):
        # The kernel pads struct ktr_entry to 32 bytes.
        self.assertEqual(ktrace.ENTRY.size, 32)

    def test_mask(self):
        self.assertEqual(ktrace.parse_mask("sched,ipi"),
                         ktrace.CLASSES["sched"] | ktrace.CLASSES["ipi"])
        self.assertEqual(ktrace.parse_mask("all"), sum(ktrace.CLASSES.values()))
        self.assertEqual(ktrace.parse_mask("0x4"), 4)
        self.assertEqual(ktrace.parse_mask(""), 0)
        with self.assertRaises(HarnessError):
            ktrace.parse_mask("nonsense")

    def test_decode_wraps(self):
        # The CPU wrote ENTRIES + 2 events: the ring keeps the last ENTRIES,
        # and the two newest are in slots 0 and 1.
        last = ktrace.ENTRIES - 1
        raw = ring({last: (100, EV["IDLE"], 0, 0, 0, 0),
                    0: (200, EV["WAKE"], 1, 0, 0, 0),
                    1: (300, EV["SWITCH"], 7, 0, 0, 0)})
        events = ktrace.decode([raw], [ktrace.ENTRIES + 2])
        self.assertEqual(len(events), ktrace.ENTRIES)
        self.assertEqual([e.kind for e in events[-3:]], ["IDLE", "WAKE", "SWITCH"])
        self.assertEqual(events[-1].a, 7)

    def test_timeline_order(self):
        # Events of two CPUs come out in the order of their time stamps.
        cpu0 = ring({0: (1000, EV["IPI_SEND"], 1, 1, 42, 0),
                     1: (4000, EV["IPI_DONE"], 1, 3000, 0, 0)})
        cpu1 = ring({0: (2000, EV["IPI_TASK"], 1, 42, 0, 0)})
        events = ktrace.decode([cpu0, cpu1], [2, 1])
        who = lambda ep: {42: "pm(42)"}.get(ep, str(ep))
        text = ktrace.timeline(events, 1000, who).splitlines()
        self.assertEqual(len(text), 3)
        self.assertIn("IPI to CPU 1: STOP_PROC pm(42)", text[0])
        self.assertIn("cpu1", text[1])
        self.assertIn("do request STOP_PROC pm(42)", text[1])
        self.assertIn("did the request in 3000.0 us", text[2])
        # With 1000 TSC ticks per ms, the first event is 3000 us before the last.
        self.assertTrue(text[0].strip().startswith("-3000.0"))

    def test_timeline_filters(self):
        cpu0 = ring({0: (10, EV["IDLE"], 0, 0, 0, 0)})
        cpu1 = ring({0: (20, EV["SWITCH"], 5, 0, 0, 0)})
        events = ktrace.decode([cpu0, cpu1], [1, 1])
        who = str
        self.assertEqual(len(ktrace.timeline(events, 1000, who, cpu=1).splitlines()), 1)
        self.assertIn("return to 5", ktrace.timeline(events, 1000, who, match="return"))
        self.assertIn("no events", ktrace.timeline([], 1000, who))


if __name__ == "__main__":
    unittest.main()
