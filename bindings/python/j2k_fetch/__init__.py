"""Fetch a JPEG 2000 image at a discard level over HTTP Range requests,
reading only the bytes that level needs, and transcode it to HTJ2K.

    import j2k_fetch
    image = j2k_fetch.fetch("http://cdn.example/texture?id=...", discard=2)
    open("out.j2c", "wb").write(image.data)

The calls release the GIL while they download and transcode, so threads
fetch several images at once; ``fetch_async`` runs one in a thread for
asyncio. The C library (libj2kfetch_c) is found next to this package, through
``J2K_FETCH_LIB``, in the repository's build folder, or on the library path.
"""
from __future__ import annotations

import asyncio
import ctypes
import ctypes.util
import os
import sys
from dataclasses import dataclass
from pathlib import Path
from typing import Callable, Optional, Union

__all__ = ["Format", "Image", "J2kFetchError", "fetch", "fetch_url", "fetch_file", "fetch_memory",
           "fetch_with", "fetch_async", "has_http", "version"]


class Format:
    HTJ2K = 0  # HTJ2K codestream
    JPH = 1    # HTJ2K in a JPH file
    PART1 = 2  # reduced Part 1 codestream, not transcoded


_FORMATS = {"htj2k": Format.HTJ2K, "jph": Format.JPH, "part1": Format.PART1}


class J2kFetchError(Exception):
    """An HTTP or read failure, a file the library cannot read, or an
    unsupported progression order."""


@dataclass
class Image:
    data: bytes          # the output file, in the requested format
    width: int
    height: int
    source_size: int     # size of the source file
    bytes_read: int      # bytes downloaded (or read)
    requests: int
    strategy: str        # "whole_file", "walk", "ladder", "walk+rest", "ladder+rest", "whole_file_unreduced"
    rtt_ms: float        # the link the walk measured (0 when not measured)
    bandwidth: float     # bytes per second (0 when not measured)
    read_ahead: int      # the last read-ahead
    switch_reason: str   # why the walk fetched the rest of a tile ("" if it did not)
    progression: str     # progression order of the source: "LRCP" or "RLCP"
    layers: int          # quality layers in the source
    levels_before: int   # decomposition levels in the source
    levels_after: int    # decomposition levels in the output
    reason: str          # why the strategy was chosen
    reduced: bool = True  # False: unreduced_fallback returned the whole file at full size
    layers_kept: int = 0  # quality layers in the output (fewer when max_layers or approximate dropped some)
    layer_ladder: bool = False  # the source had the Second Life viewer's layer sizes


class _Options(ctypes.Structure):
    _fields_ = [
        ("struct_size", ctypes.c_uint32),
        ("discard", ctypes.c_uint32),
        ("format", ctypes.c_uint32),
        ("keep_layers", ctypes.c_uint32),
        ("threads", ctypes.c_uint32),
        ("force_whole_file", ctypes.c_uint32),
        ("read_ahead", ctypes.c_uint64),
        ("first_read", ctypes.c_uint64),
        ("whole_file_below", ctypes.c_uint64),
        ("min_discard_for_walk", ctypes.c_uint32),
        ("max_walk_requests", ctypes.c_uint32),
        ("max_read_ahead", ctypes.c_uint64),
        ("adaptive", ctypes.c_uint32),
        ("progression", ctypes.c_int32),
        ("unreduced_fallback", ctypes.c_uint32),
        ("use_layer_ladder", ctypes.c_uint32),
        ("max_layers", ctypes.c_uint32),
        ("approximate", ctypes.c_uint32),
    ]


_READ_FN = ctypes.CFUNCTYPE(ctypes.c_int64, ctypes.c_void_p, ctypes.c_uint64, ctypes.c_uint64,
                            ctypes.c_void_p, ctypes.POINTER(ctypes.c_uint64),
                            ctypes.c_void_p, ctypes.c_size_t)


def _lib_names():
    if sys.platform == "win32":
        return ["j2kfetch_c.dll"]
    if sys.platform == "darwin":
        return ["libj2kfetch_c.dylib", "libj2kfetch_c.0.dylib"]
    return ["libj2kfetch_c.so", "libj2kfetch_c.so.0"]


def _load():
    env = os.environ.get("J2K_FETCH_LIB")
    if env:
        return ctypes.CDLL(env)
    here = Path(__file__).resolve().parent
    candidates = [str(d / n) for d in (here, here.parent.parent.parent / "build") for n in _lib_names()]
    candidates = [c for c in candidates if os.path.exists(c)]
    found = ctypes.util.find_library("j2kfetch_c")
    if found:
        candidates.append(found)
    errors = []
    for c in candidates:
        try:
            return ctypes.CDLL(c)
        except OSError as e:
            errors.append(str(e))
    raise ImportError("libj2kfetch_c not found: build it with CMake or set J2K_FETCH_LIB"
                      + (" (" + "; ".join(errors) + ")" if errors else ""))


_lib = _load()
_Result = ctypes.c_void_p
_ERR = ctypes.c_char_p
for name, args in (("j2kf_fetch_url", [ctypes.c_char_p]), ("j2kf_fetch_file", [ctypes.c_char_p]),
                   ("j2kf_fetch_memory", [ctypes.c_void_p, ctypes.c_size_t]),
                   ("j2kf_fetch_callback", [_READ_FN, ctypes.c_void_p])):
    f = getattr(_lib, name)
    f.argtypes = args + [ctypes.POINTER(_Options), ctypes.c_char_p, ctypes.c_size_t]
    f.restype = _Result
_lib.j2kf_options_init.argtypes = [ctypes.POINTER(_Options)]
_lib.j2kf_options_init.restype = None
for name, restype in (("data", ctypes.c_void_p), ("size", ctypes.c_size_t), ("width", ctypes.c_uint32),
                      ("height", ctypes.c_uint32), ("source_size", ctypes.c_uint64),
                      ("bytes_read", ctypes.c_uint64), ("requests", ctypes.c_uint32),
                      ("strategy", ctypes.c_char_p), ("rtt_ms", ctypes.c_double),
                      ("bandwidth", ctypes.c_double), ("read_ahead", ctypes.c_uint64),
                      ("switch_reason", ctypes.c_char_p), ("progression", ctypes.c_char_p),
                      ("layers", ctypes.c_uint32), ("levels_before", ctypes.c_uint32),
                      ("levels_after", ctypes.c_uint32), ("reason", ctypes.c_char_p),
                      ("reduced", ctypes.c_int), ("layers_kept", ctypes.c_uint32),
                      ("layer_ladder", ctypes.c_int)):
    f = getattr(_lib, "j2kf_result_" + name)
    f.argtypes = [_Result]
    f.restype = restype
_lib.j2kf_result_free.argtypes = [_Result]
_lib.j2kf_result_free.restype = None
_lib.j2kf_has_http.restype = ctypes.c_int
_lib.j2kf_version.restype = ctypes.c_char_p

_ERR_LEN = 1024
_OPTION_NAMES = {
    "discard": "discard", "keep_layers": "keep_layers", "threads": "threads", "whole_file": "force_whole_file",
    "adaptive": "adaptive", "read_ahead": "read_ahead", "max_read_ahead": "max_read_ahead",
    "first_read": "first_read", "whole_file_below": "whole_file_below",
    "min_discard_for_walk": "min_discard_for_walk", "max_walk_requests": "max_walk_requests",
    "progression": "progression", "unreduced_fallback": "unreduced_fallback",
    "use_layer_ladder": "use_layer_ladder", "max_layers": "max_layers", "approximate": "approximate",
}
_PROGRESSIONS = {"input": -1, "lrcp": 0, "rlcp": 1}


def _options(discard: int, fmt: Union[int, str], kwargs) -> _Options:
    o = _Options()
    _lib.j2kf_options_init(ctypes.byref(o))
    o.discard = discard
    if isinstance(fmt, str):
        if fmt not in _FORMATS:
            raise ValueError("format must be 'htj2k', 'jph' or 'part1'")
        fmt = _FORMATS[fmt]
    o.format = fmt
    for k, v in kwargs.items():
        if k not in _OPTION_NAMES:
            raise TypeError("unknown option: " + k)
        if k == "progression" and isinstance(v, str):
            if v not in _PROGRESSIONS:
                raise ValueError("progression must be 'input', 'lrcp' or 'rlcp'")
            v = _PROGRESSIONS[v]
        setattr(o, _OPTION_NAMES[k], int(v))
    return o


def _finish(r, err) -> Image:
    if not r:
        raise J2kFetchError(err.value.decode("utf-8", "replace") or "j2k_fetch failed")
    try:
        size = _lib.j2kf_result_size(r)
        return Image(
            data=ctypes.string_at(_lib.j2kf_result_data(r), size) if size else b"",
            width=_lib.j2kf_result_width(r), height=_lib.j2kf_result_height(r),
            source_size=_lib.j2kf_result_source_size(r), bytes_read=_lib.j2kf_result_bytes_read(r),
            requests=_lib.j2kf_result_requests(r),
            strategy=(_lib.j2kf_result_strategy(r) or b"").decode(),
            rtt_ms=_lib.j2kf_result_rtt_ms(r), bandwidth=_lib.j2kf_result_bandwidth(r),
            read_ahead=_lib.j2kf_result_read_ahead(r),
            switch_reason=(_lib.j2kf_result_switch_reason(r) or b"").decode(),
            progression=(_lib.j2kf_result_progression(r) or b"").decode(),
            layers=_lib.j2kf_result_layers(r),
            levels_before=_lib.j2kf_result_levels_before(r),
            levels_after=_lib.j2kf_result_levels_after(r),
            reason=(_lib.j2kf_result_reason(r) or b"").decode(),
            reduced=bool(_lib.j2kf_result_reduced(r)),
            layers_kept=_lib.j2kf_result_layers_kept(r),
            layer_ladder=bool(_lib.j2kf_result_layer_ladder(r)),
        )
    finally:
        _lib.j2kf_result_free(r)


def fetch_url(url: str, discard: int = 0, format: Union[int, str] = Format.HTJ2K, **options) -> Image:
    """Fetch an http:// or https:// URL with Range requests (libcurl).

    Options: keep_layers, threads, whole_file, adaptive, read_ahead,
    max_read_ahead, first_read, whole_file_below, min_discard_for_walk,
    max_walk_requests, progression ('input', 'lrcp', 'rlcp'),
    unreduced_fallback, use_layer_ladder, max_layers, approximate."""
    o = _options(discard, format, options)
    err = ctypes.create_string_buffer(_ERR_LEN)
    return _finish(_lib.j2kf_fetch_url(url.encode(), ctypes.byref(o), err, _ERR_LEN), err)


def fetch_file(path: Union[str, os.PathLike], discard: int = 0, format: Union[int, str] = Format.HTJ2K,
               **options) -> Image:
    """Read a local file, only the parts the discard level needs."""
    o = _options(discard, format, options)
    err = ctypes.create_string_buffer(_ERR_LEN)
    return _finish(_lib.j2kf_fetch_file(os.fsencode(path), ctypes.byref(o), err, _ERR_LEN), err)


def fetch_memory(data: Union[bytes, bytearray, memoryview], discard: int = 0,
                 format: Union[int, str] = Format.HTJ2K, **options) -> Image:
    """Reduce and transcode a file already in memory."""
    o = _options(discard, format, options)
    err = ctypes.create_string_buffer(_ERR_LEN)
    buf = (ctypes.c_char * len(data)).from_buffer_copy(data) if len(data) else None
    return _finish(_lib.j2kf_fetch_memory(buf, len(data), ctypes.byref(o), err, _ERR_LEN), err)


def fetch_with(read: Callable[[int, int], bytes], discard: int = 0, format: Union[int, str] = Format.HTJ2K,
               size: Optional[int] = None, **options) -> Image:
    """Fetch through your own reader: ``read(offset, length)`` returns up to
    ``length`` bytes at ``offset`` (fewer only at the end). An exception it
    raises ends the fetch with its message. ``size`` is the resource's size,
    if known."""
    o = _options(discard, format, options)
    err = ctypes.create_string_buffer(_ERR_LEN)

    def trampoline(_user, offset, length, out, total, err_out, err_len):
        try:
            chunk = bytes(read(offset, length))[:length]
            ctypes.memmove(out, chunk, len(chunk))
            if size is not None:
                total[0] = size
            return len(chunk)
        except BaseException as e:  # noqa: BLE001 - reported through the C error buffer
            msg = (str(e) or type(e).__name__).encode("utf-8", "replace")[: max(err_len - 1, 0)]
            if err_len and err_out:
                ctypes.memmove(err_out, msg + b"\0", len(msg) + 1)
            return -1

    cb = _READ_FN(trampoline)
    return _finish(_lib.j2kf_fetch_callback(cb, None, ctypes.byref(o), err, _ERR_LEN), err)


def fetch(source: Union[str, os.PathLike, bytes, bytearray, memoryview], discard: int = 0,
          format: Union[int, str] = Format.HTJ2K, **options) -> Image:
    """Fetch a URL, a path, a file:// URL or bytes."""
    if isinstance(source, (bytes, bytearray, memoryview)):
        return fetch_memory(source, discard, format, **options)
    s = os.fspath(source)
    if s[:8].lower().startswith(("http://", "https://")):
        return fetch_url(s, discard, format, **options)
    if s.startswith("file://"):
        from urllib.parse import unquote, urlparse
        s = unquote(urlparse(s).path)
    return fetch_file(s, discard, format, **options)


async def fetch_async(source, discard: int = 0, format: Union[int, str] = Format.HTJ2K, **options) -> Image:
    """``fetch`` in a worker thread, for asyncio."""
    return await asyncio.to_thread(fetch, source, discard, format, **options)


def has_http() -> bool:
    """Whether fetch_url is available (the library was built with libcurl)"""
    return bool(_lib.j2kf_has_http())


def version() -> str:
    return _lib.j2kf_version().decode()
