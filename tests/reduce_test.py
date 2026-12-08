"""Fetches test files at every discard level, from disk and through the local
Range server, and checks that OpenJPEG decodes the reduced codestream to the
same pixels as the full file decoded with "-r <discard>".

With --htj2k the output is transcoded to HTJ2K (on fewer files, from disk
only) and must decode to the same pixels too.

usage: python3 -I reduce_test.py <j2k_fetch> <data dir> [--htj2k]
Skipped (exit 77) when opj_decompress is not installed.
"""
import json
import os
import shutil
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import range_server  # noqa: E402

FILES = [
    "lrcp_layers.j2k", "rlcp_layers.j2k", "lrcp_tiles.jp2", "opj_lrcp_plt_tlm.j2k",
    "opj_lrcp_tiles_plt.j2k", "opj_rlcp_plt.jp2", "opj_rlcp_tp_r.j2k", "lrcp_allmodes.j2k",
    "lrcp_sop_eph.j2k", "lrcp_precincts.j2k", "rlcp_tiles_odd.j2k", "lrcp_subsampled.j2k",
    "lrcp_tile_offset.j2k", "lrcp_7layers_512.j2k", "rgba_lrcp.j2k",
]
# Decoded to .raw: PPM holds only 1 or 3 components
RAW = {"rgba_lrcp.j2k"}
WALK = ["--whole-below", "0", "--read-ahead", "512", "--first-read", "512"]
HTJ2K_FILES = ["lrcp_layers.j2k", "opj_lrcp_tiles_plt.j2k", "lrcp_allmodes.j2k", "lrcp_sop_eph.j2k",
               "lrcp_subsampled.j2k", "lrcp_7layers_512.j2k", "rgba_lrcp.j2k"]


def main():
    tool, data = sys.argv[1], sys.argv[2]
    htj2k = "--htj2k" in sys.argv[3:]
    opj = shutil.which("opj_decompress")
    if not opj:
        print("reduce_test: opj_decompress not found, skipped")
        return 77
    server = range_server.start(data)
    base = "http://127.0.0.1:%d/full/" % server.server_address[1]
    failures = 0
    checked = 0
    with tempfile.TemporaryDirectory() as tmp:
        for name in (HTJ2K_FILES if htj2k else FILES):
            path = os.path.join(data, name)
            info = subprocess.run([tool, path, "-d", "0", "--json", "--part1"], capture_output=True, text=True, check=True)
            levels = json.loads(info.stdout)["levels_before"]
            for d in range(levels + 1):
                ext = ".raw" if name in RAW else ".ppm"
                ref = os.path.join(tmp, "ref" + ext)
                subprocess.run([opj, "-i", path, "-r", str(d), "-o", ref], capture_output=True, check=True)
                with open(ref, "rb") as f:
                    want = f.read()
                sources = [path] if htj2k else [path, base + name]
                for src in sources:
                    out = os.path.join(tmp, "out.jph" if htj2k and d % 2 else "out.j2c")
                    fmt = [] if htj2k else ["--part1"]
                    r = subprocess.run([tool, src, "-d", str(d), "-o", out, "--json"] + WALK + fmt,
                                       capture_output=True, text=True)
                    if r.returncode != 0:
                        if "multiple of 2^discard" in r.stderr:
                            continue  # tiles that do not divide: refused by design
                        print("FAIL %s d=%d: %s" % (src, d, r.stderr.strip()))
                        failures += 1
                        continue
                    got_ppm = os.path.join(tmp, "out" + ext)
                    subprocess.run([opj, "-i", out, "-o", got_ppm], capture_output=True, check=True)
                    with open(got_ppm, "rb") as f:
                        got = f.read()
                    checked += 1
                    if got != want:
                        print("FAIL %s d=%d: pixels differ" % (src, d))
                        failures += 1
    server.shutdown()
    print("reduce_test%s: %d comparisons, %s" % (" (HTJ2K)" if htj2k else "", checked, "all match" if not failures else "%d failed" % failures))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
