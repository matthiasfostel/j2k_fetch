'use strict';
// Tests the Node addon against the native j2k_fetch: files, memory and HTTP
// (through tests/range_server.py), concurrent fetches and errors.
//   node bindings/node/test/test.js <tests/data dir> <native j2k_fetch>
// The addon is found as index.js finds it (J2K_FETCH_ADDON or build/).
const fs = require('fs');
const os = require('os');
const path = require('path');
const { execFileSync, spawn } = require('child_process');
const { pathToFileURL } = require('url');

const { fetchImage, info, Progression } = require('..');

const [dataDir, nativeTool] = process.argv.slice(2).map((p) => path.resolve(p));
const tmp = fs.mkdtempSync(path.join(os.tmpdir(), 'j2kf-node-'));
let failures = 0;
let checks = 0;
const fail = (m) => {
  console.log('FAIL', m);
  failures++;
};

function native(name, discard, format, extra = []) {
  const out = path.join(tmp, 'native.' + (format === 'jph' ? 'jph' : 'j2c'));
  execFileSync(nativeTool, [path.join(dataDir, name), '-d', String(discard), '-o', out, '--whole-below', '0', '--fixed',
                            ...(format === 'part1' ? ['--part1'] : []), ...extra]);
  return fs.readFileSync(out);
}

function startServer() {
  return new Promise((resolve, reject) => {
    const srv = spawn('python3', [path.join(__dirname, '..', '..', '..', 'tests', 'range_server.py'), dataDir, '0'],
                      { stdio: ['ignore', 'pipe', 'inherit'] });
    srv.stdout.once('data', (d) => {
      const m = /127\.0\.0\.1:(\d+)/.exec(String(d));
      if (m) resolve({ srv, base: `http://127.0.0.1:${m[1]}` });
      else reject(new Error('range_server: ' + d));
    });
    srv.once('error', reject);
  });
}

const cases = [
  ['lrcp_7layers_512.j2k', 2, 'htj2k'], ['lrcp_7layers_512.j2k', 4, 'part1'], ['lrcp_7layers_512.j2k', 1, 'jph'],
  ['rgba_lrcp.j2k', 3, 'htj2k'], ['opj_lrcp_tiles_plt.j2k', 2, 'htj2k'], ['lrcp_sop_eph.j2k', 3, 'part1'],
  ['rlcp_layers.j2k', 2, 'htj2k'], ['lrcp_tiles.jp2', 1, 'htj2k'],
];
const fixed = { wholeFileBelow: 0, adaptive: false };

async function main() {
  const i = info();
  console.log('addon', i.version, 'http', i.http);
  const { srv, base } = await startServer();
  try {
    for (const [name, discard, format] of cases) {
      const want = native(name, discard, format);
      const file = path.join(dataDir, name);
      const sources = {
        path: file,
        'file URL': pathToFileURL(file),
        memory: fs.readFileSync(file),
        http: `${base}/range/${name}`,
      };
      for (const [label, src] of Object.entries(sources)) {
        const r = await fetchImage(src, { discard, format, ...fixed });
        checks++;
        if (!Buffer.isBuffer(r.data)) fail(`${name} ${label}: data is not a Buffer`);
        else if (Buffer.compare(r.data, want) !== 0) fail(`${name} d=${discard} ${format} ${label}: differs from native`);
        if (!(r.width > 0 && r.height > 0)) fail(`${name} ${label}: no size`);
        const order = name.startsWith('rlcp') ? 'RLCP' : 'LRCP';
        if (r.progression !== order || !(r.layers >= 1) || r.levelsBefore - r.levelsAfter !== discard || !r.reason) {
          fail(`${name} ${label}: ${r.progression}, ${r.layers} layers, ${r.levelsBefore} -> ${r.levelsAfter}, ${r.reason}`);
        }
        if (label === 'http' && !(r.requests >= 1 && r.bytesRead <= r.sourceSize)) {
          fail(`${name} http: requests ${r.requests}, read ${r.bytesRead} of ${r.sourceSize}`);
        }
      }
    }

    // A walk reads less than the file over HTTP, with the adaptive defaults
    const big = await fetchImage(`${base}/range/lrcp_7layers_512.j2k`, { discard: 3 });
    if (!(big.bytesRead < big.sourceSize)) fail(`adaptive walk read ${big.bytesRead} of ${big.sourceSize}`);
    if (typeof big.strategy !== 'string' || !big.strategy) fail('no strategy reported');

    // Concurrent fetches run on the thread pool and give the same bytes
    const want = native('lrcp_7layers_512.j2k', 2, 'htj2k');
    const many = await Promise.all(Array.from({ length: 8 }, (_, k) =>
      fetchImage(k % 2 ? `${base}/range/lrcp_7layers_512.j2k` : path.join(dataDir, 'lrcp_7layers_512.j2k'),
                 { discard: 2, ...fixed })));
    checks += many.length;
    many.forEach((r, k) => {
      if (Buffer.compare(r.data, want) !== 0) fail(`concurrent fetch ${k} differs`);
    });

    // Progression order of the output: as the native tool's --order, in the COD marker segment
    const sprog = (b) => {
      const i = b.indexOf(Buffer.from([0xff, 0x52]));
      return i < 0 ? -1 : b[i + 5];
    };
    for (const [name, order] of [['lrcp_7layers_512.j2k', 'rlcp'], ['rlcp_layers.j2k', 'lrcp'], ['lrcp_layers.j2k', 'rlcp']]) {
      const wantOrder = native(name, 2, 'htj2k', ['--order', order]);
      for (const progression of [order, Progression[order]]) {
        const r = await fetchImage(path.join(dataDir, name), { discard: 2, progression, ...fixed });
        checks++;
        if (Buffer.compare(r.data, wantOrder) !== 0) fail(`${name} progression ${progression}: differs from native --order`);
        if (sprog(r.data) !== Progression[order]) fail(`${name} progression ${progression}: COD says ${sprog(r.data)}`);
      }
    }

    // unreducedFallback: a file the reduction refuses comes back whole, at full size
    {
      const tp = path.join(dataDir, 'tilepart_cod.j2k');
      await fetchImage(tp, { discard: 1, ...fixed }).then(
        () => fail('tile-part COD: resolved without unreducedFallback'),
        (e) => { if (!/tile-part/.test(e.message)) fail(`tile-part COD: ${e.message}`); });
      const r = await fetchImage(tp, { discard: 1, unreducedFallback: true, progression: 'rlcp', ...fixed });
      checks++;
      if (r.reduced !== false || r.strategy !== 'whole_file_unreduced' || r.width !== 256 || r.levelsAfter !== r.levelsBefore) {
        fail(`unreducedFallback: reduced ${r.reduced}, ${r.strategy}, ${r.width}, levels ${r.levelsBefore} -> ${r.levelsAfter}`);
      }
      const ok = await fetchImage(path.join(dataDir, 'lrcp_layers.j2k'), { discard: 1, unreducedFallback: true, ...fixed });
      checks++;
      if (ok.reduced !== true || ok.width !== 128) fail('unreducedFallback: a supported file is still reduced');
    }

    // The Second Life layer sizes: the same output in fewer reads; approximate; maxLayers
    {
      const sl = path.join(dataDir, 'sl_ladder_512.j2k');
      const o = { discard: 2, format: 'part1', wholeFileBelow: 0 };
      const exact = await fetchImage(sl, o);
      const walked = await fetchImage(sl, { ...o, useLayerLadder: false });
      const approx = await fetchImage(sl, { ...o, approximate: true });
      const two = await fetchImage(sl, { ...o, maxLayers: 2 });
      checks += 4;
      if (!exact.layerLadder || exact.strategy !== 'ladder' || exact.layersKept !== 5) {
        fail(`ladder: ${exact.layerLadder} ${exact.strategy} ${exact.layersKept}`);
      }
      if (walked.strategy !== 'walk' || !walked.data.equals(exact.data)) fail(`ladder vs walk: ${walked.strategy}`);
      if (approx.layersKept !== 4 || approx.bytesRead >= exact.bytesRead) fail(`approximate: ${approx.layersKept}`);
      if (two.layersKept !== 2) fail(`maxLayers: ${two.layersKept}`);
    }

    // Errors reject the promise
    const rejects = async (label, p, re) => {
      try {
        await p;
        fail(`${label}: did not reject`);
      } catch (e) {
        if (!re.test(e.message)) fail(`${label}: unexpected message: ${e.message}`);
      }
    };
    await rejects('junk', fetchImage(new Uint8Array(100), { discard: 1 }), /JPEG 2000/);
    await rejects('missing file', fetchImage(path.join(tmp, 'nope.j2k'), { discard: 1 }), /nope\.j2k|open|No such/i);
    await rejects('HTTP 404', fetchImage(`${base}/range/nope.j2k`, { discard: 1 }), /404/);
    await rejects('RPCL', fetchImage(path.join(dataDir, 'opj_rpcl.j2k'), { discard: 1 }), /progression|RPCL/i);
    await rejects('bad format', fetchImage(path.join(dataDir, 'rgba_lrcp.j2k'), { format: 'png' }), /format/);
    await rejects('bad source', fetchImage(42), /source/);
    await rejects('bad progression', fetchImage(path.join(dataDir, 'rgba_lrcp.j2k'), { progression: 'cprl' }), /progression/);
    await rejects('bad progression number', fetchImage(path.join(dataDir, 'rgba_lrcp.j2k'), { progression: 5 }), /progression/);
  } finally {
    srv.kill();
  }
  console.log(`node addon test: ${checks} outputs compared, ${failures ? failures + ' failed' : 'all identical to native'}`);
  process.exit(failures ? 1 : 0);
}

main().catch((e) => {
  console.log('FAIL', e);
  process.exit(1);
});
