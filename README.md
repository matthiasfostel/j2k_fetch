# j2k_fetch

A C++ library and command-line tools that fetch JPEG 2000 images over HTTP(S),
download only the bytes needed for a reduced resolution, and transcode the
result to High-Throughput JPEG 2000 (HTJ2K, Part 15). Bindings for Web workers
(first), Rust, Python, Go and Node are planned.

The HTJ2K transcoder is [OpenHTJ2K](https://github.com/matthiasfostel/OpenHTJ2K),
a git submodule in `third_party/OpenHTJ2K`. To take its updates, move the
submodule to a newer commit:

```bash
git -C third_party/OpenHTJ2K pull origin main
git add third_party/OpenHTJ2K && git commit -m "Update OpenHTJ2K"
```

Status: **step 4 of 4, bindings.** The WebAssembly build is in; Node, Rust, Python and Go are next.

| Step | What | State |
|---|---|---|
| 1 | `j2k_probe`: what a CDN and its files allow | done |
| 2 | Partial fetch for a resolution (LRCP and RLCP only): `j2k_fetch` | done |
| 3 | Transcode to HTJ2K; library API, C interface | done |
| 4 | Bindings: WebAssembly (done); Node (N-API), Rust (for Tauri), Python, Go | in progress |

## Build

```bash
git clone --recursive https://github.com/matthiasfostel/j2k_fetch   # or: git submodule update --init
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

Needs CMake 3.16+, a C++17 compiler and libcurl (`libcurl4-openssl-dev` on
Debian/Ubuntu). `-DJ2KF_WITH_OPENHTJ2K=OFF` leaves out the transcoding (and
the submodule). The tests also use Python 3, and OpenJPEG's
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
build/j2k_fetch <url or file> -d 2 -o out.j2c   # discard level 2, HTJ2K codestream
build/j2k_fetch <url or file> -d 2 -o out.jph   # the same in a JPH file
build/j2k_fetch <url or file> -d 2 -o out.j2k --part1   # the reduced Part 1 codestream
build/j2k_fetch <url> -d 3 --json               # transfer stats for scripts
build/j2k_fetch <url or file> -d 2 -o out.j2c --order rlcp   # HTJ2K in RLCP order
build/j2k_fetch <url or file> -d 2 -o out.j2c --unreduced-fallback   # files it can't reduce: whole, full size
build/j2k_fetch <url or file> -d 3 -o out.j2c --approximate   # Second Life textures: drop the top layers
build/j2k_fetch <url or file> -d 2 -o out.j2c --max-layers 4  # any file: keep at most 4 quality layers
```

First it builds a Part 1 codestream with `d` fewer decomposition levels. Its
packets are the input's packets for the resolutions kept, unchanged, so a
decoder gives exactly the samples it gives for the full file with "reduce d".
Then OpenHTJ2K transcodes it to HTJ2K without decoding the image (one quality
layer, or the input's with `--keep-layers`), in the input's progression order
or the one `--order lrcp|rlcp` asks for. RLCP puts the resolutions first, so a
decoder that wants fewer of them can stop early. The tests check both outputs
against OpenJPEG's own reduce, pixel for pixel. How the bytes are fetched:

- **Small files** (64 KB or less, `--whole-below`) and **discard 0**: the whole
  file, usually in the first read.
- **RLCP, or LRCP with one layer:** the wanted resolutions are the start of each
  tile, so the walk reads packet headers from the start and stops after the
  last packet needed.
- **LRCP with several layers:** the packets needed are spread through every
  layer. Without PLT a packet's length is only in its header, so the walk
  decodes each header, keeps the packets needed and skips the others.
- **LRCP with the Second Life layer sizes** (strategy `ladder`): see below.

The walk adapts to the link. It times every read, fits a round-trip time and
a bandwidth to them, and reads ahead about what the link carries in one round
trip (4 KB to 256 KB, `--read-ahead`, `--max-read-ahead`). Before each request
it predicts how long walking on will take from how long the walk has taken so
far, and fetches the rest of the tile in one read as soon as that is predicted
to be quicker. `--max-requests` (default 64) is a hard limit, `--fixed` turns
the adaptation off, and `--min-discard-walk N` fetches multi-layer LRCP files
whole below discard level N.

Measured on the asset CDN (2048x2048, seven-layer LRCP, 1.5 MB; warm cache,
25 ms round trips, 1 MB/s), the whole file takes 1.6 s. In a simulation of that
link the adaptive walk takes 0.75 s at discard 2 and 0.7 s at discard 4; with
200 ms round trips, as on a cold cache, it switches to the rest after a few
requests (2.7 s, where the fixed 4 KB walk took 7 s on the real CDN).

### Quality layers: the Second Life layer sizes

The Second Life viewer encodes uploaded textures with Kakadu and asks for
fixed layer sizes ([llimagej2ckdu.cpp](https://github.com/secondlife/viewer/blob/main/indra/llkdu/llimagej2ckdu.cpp)):
the codestream is 600 bytes after layer 0, 2000 after layer 1, then four times
more after each layer until `width * height * components / 8` (a 2048x2048
RGB texture: 600, 2000, 8000, 32000, 128000, 512000, 1572864 bytes, 7 layers;
2048x2048 RGBA: ..., 512000, 2048000, 2097152, 8 layers; reversible textures add
one last layer with no limit). When a file has as many layers
as that rule gives for its size, and its length fits the last total,
`j2k_fetch` knows where every layer ends before it reads it:

- **Exact (default):** it reads every layer below the last one in one request,
  walks them in memory, then reads the start of the last layer, sized from the
  share of wanted bytes in the layers before. The output is the same as the
  walk's. `--no-ladder` turns this off. When the last layer is a sliver (2048000
  to 2097152 for 2048x2048 RGBA, 512000 to 524288 for 1024x1024 RGBA), the
  one read stops a layer earlier and the walk goes through the last two: the
  sliver can only be found by walking every packet header of the layer
  before it, so these files cost about what the walk costs.
- **Approximate (`--approximate`):** it also drops the top `ceil(d / 2)`
  layers, as the viewer does when it reads a prefix of the file. The image is
  slightly less sharp than the full file's at that size.
- **`--max-layers N`** keeps at most N layers of any file.

On a 2048x2048 test file with these layer sizes, in a simulation of a link
with 1 MB/s:

| Discard | Walk (25 ms / 200 ms round trips) | Exact ladder | Approximate (PSNR vs exact) |
|---|---|---|---|
| 1 (1024 px) | 36 req, 1.60 s / 4.75 s | 3 req, 0.89 s / 1.41 s | 3 req, 0.64 s / 1.17 s (43.9 dB) |
| 2 (512 px) | 30 req, 1.18 s / 3.83 s | 3 req, 0.72 s / 1.24 s | 3 req, 0.44 s / 0.97 s (49.9 dB) |
| 3 (256 px) | 16 req, 0.75 s / 1.56 s | 3 req, 0.63 s / 1.16 s | 3 req, 0.16 s / 0.68 s (46.4 dB) |
| 4 (128 px) | 12 req, 0.64 s / 1.78 s | 3 req, 0.60 s / 1.12 s | 3 req, 0.13 s / 0.65 s (51.3 dB) |
| 5 (64 px) | 10 req, 0.58 s / 1.37 s | 3 req, 0.60 s / 1.12 s | 1 req, 0.04 s / 0.22 s (48.2 dB) |

On a 2048x2048 RGBA test file (8 layers), exact takes 7-13 requests and about
the walk's time; approximate takes 3-7 requests and 0.12-0.94 s (25 ms round
trips), at 39-47 dB against exact (the same bytes cover four components, so
dropping layers costs more there).

A file whose layers end elsewhere costs more requests, never a wrong image:
the walk reads whatever the planned reads missed. Without SOP markers a
layer's start can't be found by guessing (nearly every byte offset parses as
valid packet headers), so the exact mode reads the layers before the last.

The walk handles the Part 1 block coder with every code-block style (BYPASS,
TERMALL, RESET, ...), SOP/EPH, user precincts, tiles and tile-parts, image and
tile offsets, and subsampled components. It refuses other progression orders,
POC, PPM/PPT, a COD/COC in a tile-part header, the HT block coder (for now),
and, with several tiles, tile sizes that are not a multiple of 2^discard.

## Library

C++ (`include/j2k_fetch/j2k_fetch.hpp`, library `j2kfetch`):

```cpp
#include "j2k_fetch/http.hpp"
#include "j2k_fetch/j2k_fetch.hpp"

j2kf::HttpOptions http;
http.allow_full_download = true;           // cope with servers that ignore Range
j2kf::HttpRangeSource source(url, http);   // or FileRangeSource, MemoryRangeSource, your own RangeSource

j2kf::FetchOptions opt;
opt.reduce.discard = 2;
opt.format = j2kf::OutputFormat::htj2k_codestream;  // or jph, part1_codestream
j2kf::FetchResult r = j2kf::fetch(source, opt);     // throws j2kf::fetch_error
// r.data: the file; r.info: width, height, strategy, bytes_read, reads, ...
```

C (`include/j2k_fetch/j2k_fetch.h`, shared library `j2kfetch_c`), for the
bindings:

```c
j2kf_options o;
j2kf_options_init(&o);
o.discard = 2;
char err[256];
j2kf_result* r = j2kf_fetch_url(url, &o, err, sizeof err);  /* or _file, _memory, _callback */
if (r) {
  fwrite(j2kf_result_data(r), 1, j2kf_result_size(r), out);
  j2kf_result_free(r);
}
```

`j2kf_fetch_callback` takes a read function `(offset, length) -> bytes`, so a
binding can use its own HTTP client (the browser's `fetch`, for example).

## WebAssembly

```bash
emcmake cmake -B build-wasm -DCMAKE_BUILD_TYPE=Release -DJ2KF_WITH_CURL=OFF
cmake --build build-wasm -j      # the package is build-wasm/web (package.json, .mjs, .wasm, .d.ts)
```

The module reads synchronously through a reader function `(offset, length) =>
{ bytes, total }`, so it runs in a Web worker (synchronous `XMLHttpRequest`
with a Range header) or anywhere a reader can answer synchronously, such as
Node.js with bytes in memory:

```js
import { fetchImage, bufferReader } from 'j2k-fetch';
const r = await fetchImage(bufferReader(bytes), { discard: 2 });   // r.data: HTJ2K
```

On a page, `client.mjs` runs `worker.mjs` in a pool of module workers:

```js
import { J2kFetcher } from 'j2k-fetch/client';
const r = await new J2kFetcher({ workers: 4 }).fetch(url, { discard: 2, format: 'jph' });
```

**Browsers enforce CORS.** The server must allow the page's origin and expose
`Content-Range`, and an `https://` page cannot read an `http://` URL. The asset
CDN does neither, so in a browser this needs a relay in front of it. The
project's targets are Node, Electron and Tauri, where native bindings (next)
fetch with libcurl and no CORS. `build-wasm/web/demo.html` is a small demo
page.

`web/test/node_test.mjs` and `web/test/browser_test.mjs` (headless Chromium,
workers fetching cross-origin from the local test server) check that the
module's output is byte for byte the native tool's.

## Node.js and Electron

A Node-API addon over the C interface, with libcurl inside: no CORS, any
`http://` or `https://` URL, and the fetch and transcode run on the libuv
thread pool, so several images download at once (`UV_THREADPOOL_SIZE`, 4 by
default). It works in Electron's main process (or a utility process); pass
the result to a renderer over IPC.

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release -DJ2KF_BUILD_NODE=ON
cmake --build build -j --target j2kfetch_node   # build/bindings/node/j2kfetch_node.node
```

```js
const { fetchImage } = require('./bindings/node');
const r = await fetchImage('http://cdn.example/texture?id=...', { discard: 2 });
// r.data: Buffer (HTJ2K codestream), r.width, r.height, r.bytesRead, r.requests, r.strategy
```

The source can also be a file path, a `file:` URL or a `Buffer`. Options are
the C options in camelCase (`discard`, `format: 'htj2k' | 'jph' | 'part1'`,
`keepLayers`, `progression: 'input' | 'lrcp' | 'rlcp'`, `wholeFile`, `unreducedFallback`, `approximate`, `maxLayers`, `adaptive`, `readAhead`, ...), and errors reject
the promise. The addon uses Node-API 8, so one build runs on Node 16 and later
and on Electron without rebuilding against Electron's headers.
`J2K_FETCH_ADDON` points `index.js` at another copy of the `.node` file.
`bindings/node/test/test.js` (in ctest) compares files, memory and HTTP
fetches, and concurrent ones, with the native tool's output.

## Rust and Tauri

`bindings/rust` is the `j2k-fetch` crate. Its build script builds the library
with CMake and links it statically, so the application ships as one binary;
it needs CMake, a C++17 compiler and libcurl's development files. Cargo checks
out the OpenHTJ2K submodule for a git dependency:

```toml
[dependencies]
j2k-fetch = { git = "https://github.com/matthiasfostel/j2k_fetch" }
```

```rust
let image = j2k_fetch::fetch_url(url, &j2k_fetch::Options::discard(2))?;
// image.data: Vec<u8> (HTJ2K), image.width, image.height, image.bytes_read, image.requests
```

`fetch_file`, `fetch_memory`, `fetch` (URL or path) and `fetch_with` (your own
`RangeRead`, for example another HTTP client) do the same from other sources.
The calls block, so in a Tauri command run them on a blocking thread:

```rust
#[tauri::command]
async fn texture(url: String, discard: u32) -> Result<tauri::ipc::Response, String> {
    let image = tauri::async_runtime::spawn_blocking(move || {
        j2k_fetch::fetch_url(&url, &j2k_fetch::Options::discard(discard))
    })
    .await
    .map_err(|e| e.to_string())?
    .map_err(|e| e.to_string())?;
    Ok(tauri::ipc::Response::new(image.data))   // raw bytes to the webview, no JSON
}
```

`J2K_FETCH_BUILD_DIR` points the build script at an existing CMake build
instead. `cargo test` in `bindings/rust` compares every source kind with the
native tool's output.

## Python

`bindings/python` is a ctypes package over the shared C library
(`libj2kfetch_c`), with no compiled extension of its own. `pyproject.toml` at
the top builds it into a wheel with the library inside (scikit-build-core runs
CMake), so it installs like any package:

```bash
pip install .                       # or: pip wheel . / python -m build
```

The `Python wheels` workflow builds wheels for Linux (x86_64, aarch64; with
libcurl inside) and macOS (arm64) with cibuildwheel, plus an sdist, and keeps
them as workflow artifacts. A wheel is `py3-none-<platform>`: one per platform
serves every Python 3.9+. In a source checkout the package also finds the
library through `J2K_FETCH_LIB` or in the repository's `build` folder.
For HTTPS, the library uses `J2KF_CA_BUNDLE`, `CURL_CA_BUNDLE` or
`SSL_CERT_FILE` when set, and otherwise finds the system's CA certificates.

```python
import j2k_fetch
image = j2k_fetch.fetch("http://cdn.example/texture?id=...", discard=2)   # or a path, or bytes
open("out.j2c", "wb").write(image.data)        # image.width, image.bytes_read, image.requests, ...
image = await j2k_fetch.fetch_async(url, discard=2, format="jph")
```

The calls release the GIL, so threads fetch several images at once.
`fetch_with(read, discard, size=...)` fetches through your own
`read(offset, length)`; options are keyword arguments (`whole_file`,
`approximate`, `max_layers`, `adaptive`, `read_ahead`, ...); errors raise `J2kFetchError`. Its tests run in
ctest.

## Go

`bindings/go` is a cgo package, `github.com/matthiasfostel/j2k_fetch/bindings/go`,
that links the static libraries of the CMake build in `build/` into the Go
binary. To link a build elsewhere, use `-tags j2kfetch_external` and set
`CGO_LDFLAGS`.

```go
img, err := j2kfetch.FetchURL(url, j2kfetch.Discard(2))   // img.Data, img.Width, img.BytesRead, ...
```

`FetchFile`, `FetchMemory`, `Fetch` (URL or path) and `FetchReader` (an
`io.ReaderAt` with a `Size`) do the same from other sources; errors are
`*j2kfetch.Error`. The calls are safe from several goroutines. `go test` in
`bindings/go` compares every source kind with the native tool's output.

## Layout

```
include/j2k_fetch/   public headers
src/                 core (no network), libcurl transport, C++ API, C interface
third_party/         OpenHTJ2K (submodule)
tools/              j2k_probe and j2k_fetch
tests/               unit tests, a local Range/CORS test server, test files
web/                 WebAssembly package sources, demo and tests
bindings/node/       Node.js addon (Node-API) and its test
bindings/rust/       Rust crate (j2k-fetch)
bindings/python/     Python package (ctypes)
bindings/go/         Go package (cgo)
```

`tests/range_server.py <folder> [port]` also runs on its own, to try the probe
against a server that supports Range and CORS, one that ignores Range, and so on.
