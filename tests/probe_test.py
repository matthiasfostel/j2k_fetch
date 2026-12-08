"""Runs j2k_probe against tests/range_server.py in each of its modes.

usage: python3 -I probe_test.py <j2k_probe> <data dir>
"""
import json
import os
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import range_server  # noqa: E402

failures = 0


def check(cond, what):
    global failures
    if not cond:
        failures += 1
        print("FAIL:", what)


def probe(tool, url, *extra):
    out = subprocess.run([tool, "--json", url, *extra], capture_output=True, text=True, timeout=60)
    try:
        return out.returncode, json.loads(out.stdout)
    except json.JSONDecodeError:
        print(out.stdout, out.stderr)
        raise


def main():
    tool, data = sys.argv[1], sys.argv[2]
    server = range_server.start(data)
    base = "http://127.0.0.1:%d" % server.server_address[1]
    size = os.path.getsize(os.path.join(data, "opj_lrcp_plt_tlm.j2k"))

    # Range and CORS supported: headers read with a few small requests
    rc, r = probe(tool, base + "/full/opj_lrcp_plt_tlm.j2k", "--block-size", "1024")
    check(rc == 0, "full: exit code")
    s = r["server"]
    check(s["range_supported"], "full: range")
    check(s["total_size"] == size, "full: size")
    check(s["multi_range_supported"], "full: multipart")
    check(s["past_end_status"] == 416, "full: 416")
    check(s["cors"]["get_ok"] and s["cors"]["exposes_content_range"], "full: cors")
    check(s["cors"]["preflight_ok"], "full: preflight")
    check(s["cors"]["browser_ready"], "full: browser ready")
    check(r["file"]["progression"] == "LRCP" and r["file"]["tile_parts_with_plt"] == 1, "full: file")
    check(r["verdict"]["locate"] == "exact_plt", "full: verdict")
    check(not r["transfer"]["full_download"], "full: no full download")
    check(r["transfer"]["bytes"] < size / 4, "full: read %d of %d bytes" % (r["transfer"]["bytes"], size))

    # Range but no CORS: fine natively, not for the web
    rc, r = probe(tool, base + "/range/rlcp_layers.j2k")
    check(rc == 0, "range: exit code")
    check(r["server"]["range_supported"], "range: range")
    check(not r["server"]["cors"]["get_ok"], "range: no cors")
    check(not r["server"]["cors"]["browser_ready"], "range: not browser ready")
    check(r["verdict"]["locate"] == "tile_part_prefix", "range: verdict")

    # Content-Range not exposed: the page cannot learn the size
    rc, r = probe(tool, base + "/cors-noexpose/lrcp_layers.j2k")
    check(r["server"]["cors"]["get_ok"], "noexpose: allow origin")
    check(not r["server"]["cors"]["exposes_content_range"], "noexpose: not exposed")
    check(not r["server"]["cors"]["browser_ready"], "noexpose: not browser ready")
    check(r["verdict"]["locate"] == "whole_file", "noexpose: LRCP without PLT")

    # Range ignored: the probe says so and still reads the file
    rc, r = probe(tool, base + "/norange/opj_rlcp_plt.jp2")
    check(rc == 0, "norange: exit code")
    check(not r["server"]["range_supported"], "norange: no range")
    check(r["server"]["range_status"] == 200, "norange: 200")
    check(r["transfer"]["full_download"], "norange: full download")
    check(r["file"]["container"] == "JP2" and r["file"]["progression"] == "RLCP", "norange: file")

    # A refused order
    rc, r = probe(tool, base + "/full/opj_rpcl.j2k", "--no-cors")
    check(not r["verdict"]["order_supported"], "rpcl: refused")
    check("cors" in r["server"] and r["server"]["cors"]["origin"] == "", "rpcl: no cors check")

    # Missing file
    rc, r = probe(tool, base + "/full/missing.j2k")
    check(rc == 1 and "error" in r, "missing: error")

    # Local file
    rc, r = probe(tool, os.path.join(data, "lrcp_tiles.jp2"))
    check(rc == 0 and "server" not in r and r["file"]["tile_parts"] == 4, "local file")

    server.shutdown()
    print("probe_test: %s" % ("all checks passed" if not failures else "%d check(s) failed" % failures))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
