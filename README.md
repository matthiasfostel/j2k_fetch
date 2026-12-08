# j2k_fetch

A C++ library and command-line tools that fetch JPEG 2000 images over HTTP(S),
download only the bytes needed for a reduced resolution, and transcode the
result to High-Throughput JPEG 2000 (HTJ2K, Part 15). Bindings for Web workers
(first), Rust, Python, Go and Node are planned.

The JPEG 2000 codec is [OpenHTJ2K](https://github.com/matthiasfostel/OpenHTJ2K);
it will be added as a git submodule when the transcoding step lands, so that its
updates come in by moving the submodule's commit.

Status: **step 1 of 4, the probe tool.**

| Step | What | State |
|---|---|---|
| 1 | `j2k_probe`: what a CDN and its files allow | done |
| 2 | Partial fetch for a resolution (LRCP and RLCP only) | planned |
| 3 | Transcode to HTJ2K; library API, C interface, `j2k_fetch` CLI | planned |
| 4 | Bindings: Web worker, then Rust, Python, Go, Node | planned |

## Build

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

Needs CMake 3.16+, a C++17 compiler and libcurl (`libcurl4-openssl-dev` on
Debian/Ubuntu). The tests also use Python 3. `-DJ2KF_WITH_CURL=OFF` builds only
the core library, which has no network dependency.

## j2k_probe

```bash
build/j2k_probe https://cdn.example.com/images/photo.jp2 --origin https://app.example.com
build/j2k_probe photo.j2k              # a local file: the file checks only
build/j2k_probe <url> --json           # for scripts
```

It answers the questions that decide how partial fetching can work:

- **Server:** does a ranged GET return 206 with a `Content-Range` and the total
  size? Are several ranges per request supported (`multipart/byteranges`)? Is
  the body compressed in transit (which would break byte offsets)? It also shows
  `ETag`, caching and CDN headers.
- **Browser:** for the page origin given with `--origin`, does the server send
  `Access-Control-Allow-Origin`, and does it expose `Content-Range` so the page
  can read the file size? Does it answer a preflight for the `Range` header
  (needed only for several ranges per request; current browsers send a single
  `bytes=a-b` range without one)?
- **File:** JP2/JPH/codestream, size, tiles, block coder, progression order,
  quality layers, resolution levels, and the markers that locate packets: TLM,
  PLM, PPM in the main header, PLT and PPT in each tile-part header.
- **Verdict:** whether the order is supported (LRCP or RLCP; others are
  refused), and how packets for a resolution can be found:

  | `locate` | Meaning |
  |---|---|
  | `exact_plt` / `exact_plm` | packet lengths are in the headers: fetch exactly the packets needed |
  | `packed_headers` | packet headers are in PPM/PPT: decode them to get the lengths |
  | `tile_part_prefix` | RLCP (or one-layer LRCP): the wanted resolutions are the start of each tile |
  | `whole_file` | LRCP with several layers and no lengths: fetch the whole file, or walk packet headers with many small requests |

The probe reads only the headers: with 16 KB reads (`--block-size`) that is
usually one or two requests. When a server ignores `Range`, it says so and
reads the whole file to report on it.

## Layout

```
include/j2k_fetch/   public headers
src/                 core (no network) and the libcurl transport
tools/j2k_probe.cpp  the probe
tests/               unit tests, a local Range/CORS test server, test files
```

`tests/range_server.py <folder> [port]` also runs on its own, to try the probe
against a server that supports Range and CORS, one that ignores Range, and so on.
