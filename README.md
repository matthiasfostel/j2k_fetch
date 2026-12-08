# j2k_fetch

A C++ library and command-line tools that fetch JPEG 2000 images over HTTP(S),
download only the bytes needed for a reduced resolution, and transcode the
result to High-Throughput JPEG 2000 (HTJ2K, Part 15). Bindings for Web workers
(first), Rust, Python, Go and Node are planned.

The JPEG 2000 codec is [OpenHTJ2K](https://github.com/matthiasfostel/OpenHTJ2K);
it will be added as a git submodule when the transcoding step lands, so that its
updates come in by moving the submodule's commit.

Status: **step 2 of 4, partial fetch.**

| Step | What | State |
|---|---|---|
| 1 | `j2k_probe`: what a CDN and its files allow | done |
| 2 | Partial fetch for a resolution (LRCP and RLCP only): `j2k_fetch` | done |
| 3 | Transcode to HTJ2K; library API, C interface | planned |
| 4 | Bindings: Web worker, then Rust, Python, Go, Node | planned |

## Build

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

Needs CMake 3.16+, a C++17 compiler and libcurl (`libcurl4-openssl-dev` on
Debian/Ubuntu). The tests also use Python 3, and OpenJPEG's
`opj_decompress` (`libopenjp2-tools`, or `brew install openjpeg`) to check
decoded pixels; that test is skipped without it. `-DJ2KF_WITH_CURL=OFF` builds only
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

## j2k_fetch

```bash
build/j2k_fetch <url or file> -d 2 -o out.j2c   # discard level 2: a quarter of the width and height
build/j2k_fetch <url> -d 3 --json               # transfer stats for scripts
```

Writes a JPEG 2000 codestream with `d` fewer decomposition levels. Its packets
are the input's packets for the resolutions kept, unchanged, so a decoder gives
exactly the samples it gives for the full file with "reduce d" (the tests check
this against OpenJPEG at every level). How the bytes are fetched:

- **Small files** (64 KB or less, `--whole-below`) and **discard 0**: the whole
  file, usually in the first read.
- **RLCP, or LRCP with one layer:** the wanted resolutions are the start of each
  tile, so the walk reads packet headers from the start and stops after the
  last packet needed.
- **LRCP with several layers:** the packets needed are spread through every
  layer. Without PLT a packet's length is only in its header, so the walk
  decodes each header, keeps the packets needed and skips the others, reading
  4 KB at a time (`--read-ahead`). After 32 requests (`--max-requests`) it
  fetches the rest of the tile at once, which bounds the round trips.
  `--min-discard-walk N` fetches such files whole below discard level N.

On a 2048x2048, seven-layer LRCP file of 1.5 MB, like the large textures on
the asset CDN, discard 2 reads about 160 KB in about 24 requests.

The walk handles the Part 1 block coder with every code-block style (BYPASS,
TERMALL, RESET, ...), SOP/EPH, user precincts, tiles and tile-parts, image and
tile offsets, and subsampled components. It refuses other progression orders,
POC, PPM/PPT, a COD/COC in a tile-part header, the HT block coder (for now),
and, with several tiles, tile sizes that are not a multiple of 2^discard.

## Layout

```
include/j2k_fetch/   public headers
src/                 core (no network) and the libcurl transport
tools/              j2k_probe and j2k_fetch
tests/               unit tests, a local Range/CORS test server, test files
```

`tests/range_server.py <folder> [port]` also runs on its own, to try the probe
against a server that supports Range and CORS, one that ignores Range, and so on.
