'use strict';
// j2k-fetch for Node.js and Electron (main process): fetch a JPEG 2000 image
// at a discard level with HTTP Range requests (libcurl, no CORS), reading only
// the bytes that level needs, and transcode it to HTJ2K. Runs on the libuv
// thread pool, so several fetches run at once (UV_THREADPOOL_SIZE).
const path = require('path');

function loadAddon() {
  const candidates = [
    process.env.J2K_FETCH_ADDON,
    path.join(__dirname, 'j2kfetch_node.node'),
    path.join(__dirname, '..', '..', 'build', 'bindings', 'node', 'j2kfetch_node.node'),
  ].filter(Boolean);
  let last;
  for (const p of candidates) {
    try {
      return require(p);
    } catch (e) {
      last = e;
    }
  }
  throw new Error('j2kfetch_node.node not found: build it with -DJ2KF_BUILD_NODE=ON (' + (last && last.message) + ')');
}

const addon = loadAddon();
const Format = Object.freeze({ htj2k: 0, jph: 1, part1: 2 });
const Progression = Object.freeze({ input: -1, lrcp: 0, rlcp: 1 });

function normalize(options = {}) {
  const o = { ...options };
  if (typeof o.format === 'string') {
    if (!(o.format in Format)) throw new TypeError('format must be htj2k, jph or part1');
    o.format = Format[o.format];
  }
  if (typeof o.progression === 'string') {
    if (!(o.progression in Progression)) throw new TypeError('progression must be input, lrcp or rlcp');
    o.progression = Progression[o.progression];
  }
  return o;
}

/**
 * fetchImage(source, options) -> Promise<{ data: Buffer, width, height, ... }>
 * source: an http(s) URL, a file path or file: URL, or a Buffer/Uint8Array.
 */
function fetchImage(source, options) {
  let kind;
  let target = source;
  if (source instanceof Uint8Array) kind = 'memory';
  else if (source instanceof URL) {
    target = source.protocol === 'file:' ? require('url').fileURLToPath(source) : source.href;
    kind = source.protocol === 'file:' ? 'file' : 'url';
  } else if (typeof source === 'string') {
    if (/^https?:\/\//i.test(source)) kind = 'url';
    else if (/^file:/i.test(source)) {
      kind = 'file';
      target = require('url').fileURLToPath(source);
    } else kind = 'file';
  } else {
    return Promise.reject(new TypeError('source must be a URL, a path, or a Uint8Array'));
  }
  try {
    return addon.fetch(kind, target, normalize(options));
  } catch (e) {
    return Promise.reject(e);
  }
}

module.exports = { fetchImage, Format, Progression, info: () => addon.info() };
