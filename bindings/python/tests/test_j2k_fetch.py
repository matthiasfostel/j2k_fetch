"""Compares the Python binding's output with the native j2k_fetch tool's, for
files, memory, a custom reader and HTTP (tests/range_server.py), and checks
threads, asyncio and errors.

    J2K_FETCH_TOOL=build/j2k_fetch python3 -m unittest discover bindings/python/tests

Without the native tool (testing an installed wheel), the sources are
compared with each other instead. An installed j2k_fetch package is used
when there is one, else the one in this repository.
"""
import asyncio
import os
import subprocess
import sys
import tempfile
import unittest
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
sys.path.insert(0, str(ROOT / "tests"))
try:
    import j2k_fetch
except ImportError:
    sys.path.insert(0, str(ROOT / "bindings" / "python"))
    import j2k_fetch
import range_server  # noqa: E402

DATA = ROOT / "tests" / "data"
TOOL = os.environ.get("J2K_FETCH_TOOL", str(ROOT / "build" / "j2k_fetch"))
HAVE_TOOL = bool(TOOL) and os.path.exists(TOOL)
CASES = [
    ("lrcp_7layers_512.j2k", 2, "htj2k"), ("lrcp_7layers_512.j2k", 4, "part1"), ("lrcp_7layers_512.j2k", 1, "jph"),
    ("rgba_lrcp.j2k", 3, "htj2k"), ("opj_lrcp_tiles_plt.j2k", 2, "htj2k"), ("lrcp_sop_eph.j2k", 3, "part1"),
    ("rlcp_layers.j2k", 2, "htj2k"), ("lrcp_tiles.jp2", 1, "htj2k"),
]
FIXED = dict(whole_file_below=0, adaptive=False)


def native(name, discard, fmt):
    if not HAVE_TOOL:  # no native tool: the in-memory result is the reference
        return j2k_fetch.fetch_memory((DATA / name).read_bytes(), discard, fmt, **FIXED).data
    with tempfile.TemporaryDirectory() as tmp:
        out = os.path.join(tmp, "out.jph" if fmt == "jph" else "out.j2c")
        cmd = [TOOL, str(DATA / name), "-d", str(discard), "-o", out, "--whole-below", "0", "--fixed"]
        if fmt == "part1":
            cmd.append("--part1")
        subprocess.run(cmd, check=True, capture_output=True)
        return Path(out).read_bytes()


class J2kFetchTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.server = range_server.start(str(DATA))
        cls.base = "http://127.0.0.1:%d" % cls.server.server_address[1]

    @classmethod
    def tearDownClass(cls):
        cls.server.shutdown()

    def test_identical_to_native(self):
        self.assertTrue(j2k_fetch.has_http())
        self.assertTrue(j2k_fetch.version())
        for name, discard, fmt in CASES:
            want = native(name, discard, fmt)
            raw = (DATA / name).read_bytes()
            calls = []

            def read(offset, length):
                calls.append(offset)
                return raw[offset:offset + length]

            sources = {
                "file": lambda: j2k_fetch.fetch_file(DATA / name, discard, fmt, **FIXED),
                "memory": lambda: j2k_fetch.fetch_memory(raw, discard, fmt, **FIXED),
                "reader": lambda: j2k_fetch.fetch_with(read, discard, fmt, size=len(raw), **FIXED),
                "http": lambda: j2k_fetch.fetch_url("%s/range/%s" % (self.base, name), discard, fmt, **FIXED),
                "fetch(path)": lambda: j2k_fetch.fetch(str(DATA / name), discard, fmt, **FIXED),
                "fetch(file URL)": lambda: j2k_fetch.fetch((DATA / name).as_uri(), discard, fmt, **FIXED),
            }
            for label, run in sources.items():
                with self.subTest(name=name, discard=discard, format=fmt, source=label):
                    image = run()
                    self.assertEqual(image.data, want)
                    self.assertGreater(image.width, 0)
                    self.assertEqual(image.progression, "RLCP" if name.startswith("rlcp") else "LRCP")
                    self.assertGreaterEqual(image.layers, 1)
                    self.assertEqual(image.levels_before - image.levels_after, discard)
                    self.assertTrue(image.reason)
                    if label == "reader":
                        self.assertEqual(image.requests, len(calls))

    def test_adaptive_walk_reads_less(self):
        image = j2k_fetch.fetch(self.base + "/range/lrcp_7layers_512.j2k", discard=3)
        self.assertLess(image.bytes_read, image.source_size)
        self.assertTrue(image.strategy)

    def test_threads_and_asyncio(self):
        want = native("lrcp_7layers_512.j2k", 2, "htj2k")
        url = self.base + "/range/lrcp_7layers_512.j2k"
        with ThreadPoolExecutor(8) as pool:
            for image in pool.map(lambda k: j2k_fetch.fetch(url if k % 2 else DATA / "lrcp_7layers_512.j2k",
                                                            2, **FIXED), range(8)):
                self.assertEqual(image.data, want)

        async def many():
            return await asyncio.gather(*(j2k_fetch.fetch_async(url, 2, **FIXED) for _ in range(4)))
        for image in asyncio.run(many()):
            self.assertEqual(image.data, want)

    def test_errors(self):
        def fails(pattern, fn, *args, **kwargs):
            with self.assertRaisesRegex(j2k_fetch.J2kFetchError, pattern):
                fn(*args, **kwargs)

        fails("JPEG 2000", j2k_fetch.fetch_memory, bytes(100), 1)
        fails("nope.j2k", j2k_fetch.fetch_file, "/nonexistent/nope.j2k", 1)
        fails("404", j2k_fetch.fetch_url, self.base + "/range/nope.j2k", 1)
        fails("RPCL|progression", j2k_fetch.fetch_file, DATA / "opj_rpcl.j2k", 1)

        def down(offset, length):
            raise ConnectionError("network down")
        fails("network down", j2k_fetch.fetch_with, down, 1)
        with self.assertRaisesRegex(ValueError, "format"):
            j2k_fetch.fetch_file(DATA / "rgba_lrcp.j2k", 1, "png")
        with self.assertRaisesRegex(TypeError, "unknown option"):
            j2k_fetch.fetch_file(DATA / "rgba_lrcp.j2k", 1, bogus=1)

    def test_unreduced_fallback_and_progression(self):
        tp = DATA / "tilepart_cod.j2k"
        with self.assertRaisesRegex(j2k_fetch.J2kFetchError, "tile-part"):
            j2k_fetch.fetch_file(tp, 1)
        image = j2k_fetch.fetch_file(tp, 1, unreduced_fallback=True, progression="rlcp")
        self.assertFalse(image.reduced)
        self.assertEqual(image.strategy, "whole_file_unreduced")
        self.assertEqual(image.width, 256)
        cod = image.data.find(b"\xff\x52")
        self.assertEqual(image.data[cod + 5], 1)  # RLCP
        self.assertTrue(j2k_fetch.fetch_file(DATA / "lrcp_layers.j2k", 1, unreduced_fallback=True).reduced)

    def test_layer_ladder(self):
        sl = DATA / "sl_ladder_512.j2k"
        exact = j2k_fetch.fetch_file(sl, 2, "part1", whole_file_below=0)
        self.assertTrue(exact.layer_ladder)
        self.assertEqual(exact.strategy, "ladder")
        self.assertEqual(exact.layers_kept, 5)
        walked = j2k_fetch.fetch_file(sl, 2, "part1", whole_file_below=0, use_layer_ladder=False)
        self.assertEqual(walked.strategy, "walk")
        self.assertEqual(walked.data, exact.data)
        approx = j2k_fetch.fetch_file(sl, 2, "part1", whole_file_below=0, approximate=True)
        self.assertEqual(approx.layers_kept, 4)
        self.assertLess(approx.bytes_read, exact.bytes_read)
        self.assertEqual(j2k_fetch.fetch_file(sl, 2, max_layers=2).layers_kept, 2)


if __name__ == "__main__":
    unittest.main()
