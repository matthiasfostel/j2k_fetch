// j2k-fetch for the browser: fetch a JPEG 2000 image at a discard level,
// reading only the bytes that level needs, and transcode it to HTJ2K.
//
// Run it in a Web worker (see worker.mjs and client.mjs): the WebAssembly
// code reads synchronously, with synchronous XMLHttpRequests and Range
// headers, which browsers allow in workers but not on the main thread.
import createJ2kFetchModule from './j2k_fetch_wasm.mjs';

export const Format = Object.freeze({ htj2k: 0, jph: 1, part1: 2 });

let modulePromise = null;
const readers = new Map();
let nextHandle = 1;

/** Loads the WebAssembly module once. */
export function loadModule(moduleOptions = {}) {
  if (!modulePromise) {
    modulePromise = createJ2kFetchModule(moduleOptions).then((M) => {
      M.j2kfRead = (handle, offset, length) => {
        const reader = readers.get(handle);
        if (!reader) throw new Error('no reader ' + handle);
        return reader(offset, length);
      };
      return M;
    });
  }
  return modulePromise;
}

/**
 * A reader for a URL that sends synchronous ranged requests. The server must
 * answer Range requests (206) and, cross-origin, allow the page's origin with
 * CORS and expose Content-Range (otherwise the file size stays unknown,
 * which still works for most files). A server that ignores Range (200) sends
 * the whole file once; later reads come from it.
 */
export function rangeReader(url, { headers = {}, withCredentials = false, stats = null } = {}) {
  let whole = null;
  let total;
  return (offset, length) => {
    if (whole) return { bytes: whole.subarray(offset, offset + length), total: whole.length };
    if (total !== undefined && offset >= total) return { bytes: new Uint8Array(0), total };
    const xhr = new XMLHttpRequest();
    xhr.open('GET', url, false);
    xhr.responseType = 'arraybuffer';
    xhr.withCredentials = withCredentials;
    xhr.setRequestHeader('Range', `bytes=${offset}-${offset + length - 1}`);
    for (const [k, v] of Object.entries(headers)) xhr.setRequestHeader(k, v);
    const t0 = performance.now();
    try {
      xhr.send();
    } catch (e) {
      throw new Error(`request to ${url} failed (network error, or blocked by CORS): ${e.message}`);
    }
    if (stats) stats.push({ offset, length, status: xhr.status, ms: performance.now() - t0 });
    const range = xhr.getResponseHeader('Content-Range');
    const m = range && /\/(\d+)\s*$/.exec(range);
    if (m) total = Number(m[1]);
    if (xhr.status === 206) {
      return { bytes: new Uint8Array(xhr.response), total };
    }
    if (xhr.status === 200) {
      whole = new Uint8Array(xhr.response);
      total = whole.length;
      return { bytes: whole.subarray(offset, offset + length), total };
    }
    if (xhr.status === 416) return { bytes: new Uint8Array(0), total };
    if (xhr.status === 0) throw new Error(`request to ${url} failed (network error, or blocked by CORS)`);
    throw new Error(`HTTP ${xhr.status} for bytes ${offset}-${offset + length - 1} of ${url}`);
  };
}

/** A reader for bytes already in memory. */
export function bufferReader(buffer) {
  const bytes = buffer instanceof Uint8Array ? buffer : new Uint8Array(buffer);
  return (offset, length) => ({ bytes: bytes.subarray(offset, offset + length), total: bytes.length });
}

/**
 * Fetches `source` (a URL, or a reader function (offset, length) =>
 * {bytes, total}) at `options.discard` and returns
 * { data: Uint8Array, width, height, sourceSize, bytesRead, requests,
 *   strategy, switchReason, rttMs, bandwidth, readAhead }.
 */
export async function fetchImage(source, options = {}) {
  const M = await loadModule();
  const reader = typeof source === 'function' ? source : rangeReader(String(source), options);
  const handle = nextHandle++;
  readers.set(handle, reader);
  const errLen = 512;
  const err = M._malloc(errLen);
  const nums = M._malloc(13 * 8);
  M.j2kfLastError = '';
  try {
    const format = typeof options.format === 'string' ? Format[options.format] : (options.format ?? Format.htj2k);
    if (format === undefined) throw new Error('format must be htj2k, jph or part1');
    const r = M._j2kf_wasm_fetch(
      handle, options.discard ?? 0, format, options.keepLayers ? 1 : 0, options.wholeFile ? 1 : 0,
      options.adaptive === undefined ? -1 : options.adaptive ? 1 : 0,
      options.readAhead ?? 0, options.maxReadAhead ?? 0, options.firstRead ?? 0,
      options.wholeFileBelow ?? -1, options.minDiscardForWalk ?? -1, options.maxWalkRequests ?? 0,
      options.useLayerLadder === undefined ? -1 : options.useLayerLadder ? 1 : 0,
      options.maxLayers ?? 0, options.approximate ? 1 : 0,
      err, errLen);
    if (!r) {
      const msg = M.UTF8ToString(err);
      throw new Error(M.j2kfLastError ? `${msg}: ${M.j2kfLastError}` : msg);
    }
    try {
      M._j2kf_wasm_result_numbers(r, nums);
      const n = M.HEAPF64.subarray(nums >> 3, (nums >> 3) + 13);
      const ptr = M._j2kf_result_data(r);
      const size = M._j2kf_result_size(r);
      return {
        data: M.HEAPU8.slice(ptr, ptr + size),
        width: n[0], height: n[1], sourceSize: n[2], bytesRead: n[3], requests: n[4],
        rttMs: n[5], bandwidth: n[6], readAhead: n[7],
        progression: M.UTF8ToString(M._j2kf_result_progression(r)),
        layers: n[8], levelsBefore: n[9], levelsAfter: n[10], layersKept: n[11], layerLadder: n[12] === 1,
        strategy: M.UTF8ToString(M._j2kf_result_strategy(r)),
        reason: M.UTF8ToString(M._j2kf_result_reason(r)),
        switchReason: M.UTF8ToString(M._j2kf_result_switch_reason(r)),
      };
    } finally {
      M._j2kf_result_free(r);
    }
  } finally {
    M._free(err);
    M._free(nums);
    readers.delete(handle);
  }
}

export async function version() {
  const M = await loadModule();
  return M.UTF8ToString(M._j2kf_version());
}
