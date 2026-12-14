"""Portable tests for the development timing and renderer capture reader.
SPDX-License-Identifier: GPL-3.0-only
"""
from pathlib import Path
import sys
import tempfile
import unittest
import zlib

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "scripts"))
from bench_trace import HEADER, PERIOD, ROW, check_match, read_trace


class CaptureTests(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.folder = folder = Path(tmp.name)
        payload = bytes(700 * 3)
        crc = zlib.crc32(payload)
        header = HEADER.pack(b"C4VIEW01", b"test", 700, 1, 2, crc)
        self.capture = folder / "render.bin"
        self.capture.write_bytes(header + payload)
        self.field = PERIOD["NTSC"]
        start = 0xfffffff0
        end = (start + self.field * 3) & 0xffffffff
        (folder / "bench.out").write_text(
            f"map=test mode=record video=NTSC program=2 warmup=1 frames=2 render_crc={crc:08x} "
            f"start={start} end={end} trace_stride=60 held=1 hold_on=1 hold_off=1 "
            "extra_waits=1 free_slow=0 f1=1 f2=1 f3=0 f4plus=0 work=1.000")
        self.rows = [
            [self.field, 294912] + [0]*7 + [0, 1, 0, 80, 20, 3],
            [self.field*2, 294912] + [0]*7 + [1, 0, 1, 60, 10, 5],
        ]
        self.trace = folder / "bench.trace"
        self.save()

    def save(self):
        self.trace.write_bytes(b"".join(ROW.pack(*row) for row in self.rows))

    def test_wrap_and_odd_period(self):
        offset = self.field // 2
        self.rows[0][0] += offset - 1
        self.rows[1][0] -= offset - 1
        self.save()
        _, rows = read_trace(self.folder)
        self.assertEqual([r["fields"] for r in rows], [1, 2])

    def test_invalid_samples(self):
        for row, column in [(0, 9), (0, 10), (0, 11), (1, 0), (1, 1)]:
            with self.subTest(row=row, column=column):
                self.rows[row][column] ^= 4096 if column <= 1 else 1
                self.save()
                with self.assertRaises(ValueError):
                    read_trace(self.folder)
                self.rows[row][column] ^= 4096 if column <= 1 else 1
        self.trace.write_bytes(bytes(119))
        with self.assertRaises(ValueError):
            read_trace(self.folder)

    def test_invalid_capture(self):
        data = self.capture.read_bytes()
        for bad in (data[:63], data[:-1], data[:-1] + b"\x01", data.replace(b"test", b"diff")):
            self.capture.write_bytes(bad)
            with self.assertRaises(ValueError):
                read_trace(self.folder)

    def test_same_average_different_frames(self):
        ref = read_trace(self.folder)
        check_match(self.folder, ref, self.folder, read_trace(self.folder))
        self.rows[0][13] += 1
        self.rows[1][13] -= 1
        self.save()
        with self.assertRaisesRegex(ValueError, "frame 1 changed player_tris"):
            check_match(self.folder, ref, self.folder, read_trace(self.folder))


if __name__ == "__main__":
    unittest.main()
