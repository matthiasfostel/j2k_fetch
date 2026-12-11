// Runs the WebAssembly module under Node.js with an in-memory reader and
// compares its output with the native j2k_fetch's.
//   node web/test/node_test.mjs <build/web dir> <tests/data dir> <native j2k_fetch>
import { readFileSync, mkdtempSync } from 'node:fs';
import { execFileSync } from 'node:child_process';
import { join } from 'node:path';
import { tmpdir } from 'node:os';

import { resolve } from 'node:path';
const [webDir, dataDir, nativeTool] = process.argv.slice(2).map((p) => resolve(p));
const { fetchImage, bufferReader, version } = await import('file://' + join(webDir, 'j2k-fetch.mjs'));
const tmp = mkdtempSync(join(tmpdir(), 'j2kf-'));
let failures = 0, checks = 0;
const fail = (m) => { console.log('FAIL', m); failures++; };

console.log('module version', await version());
const cases = [
  ['lrcp_7layers_512.j2k', 2, 'htj2k'], ['lrcp_7layers_512.j2k', 4, 'part1'], ['lrcp_7layers_512.j2k', 1, 'jph'],
  ['rgba_lrcp.j2k', 3, 'htj2k'], ['opj_lrcp_tiles_plt.j2k', 2, 'htj2k'], ['lrcp_sop_eph.j2k', 3, 'part1'],
  ['rlcp_layers.j2k', 2, 'htj2k'], ['lrcp_tiles.jp2', 1, 'htj2k'],
];
for (const [name, discard, format] of cases) {
  const bytes = readFileSync(join(dataDir, name));
  const calls = [];
  const reader = bufferReader(bytes);
  const counting = (o, l) => { calls.push([o, l]); return reader(o, l); };
  const r = await fetchImage(counting, { discard, format, wholeFileBelow: 0, adaptive: false });
  const out = join(tmp, 'native.' + (format === 'jph' ? 'jph' : 'j2c'));
  execFileSync(nativeTool, [join(dataDir, name), '-d', String(discard), '-o', out, '--whole-below', '0', '--fixed',
                            ...(format === 'part1' ? ['--part1'] : [])]);
  const want = readFileSync(out);
  checks++;
  if (Buffer.compare(Buffer.from(r.data), want) !== 0) fail(`${name} d=${discard} ${format}: output differs from native`);
  const order = name.startsWith('rlcp') ? 'RLCP' : 'LRCP';
  if (r.progression !== order || r.levelsBefore - r.levelsAfter !== discard || !r.reason) {
    fail(`${name}: ${r.progression}, levels ${r.levelsBefore} -> ${r.levelsAfter}, ${r.reason}`);
  }
  if (r.requests !== calls.length) fail(`${name}: ${r.requests} requests reported, ${calls.length} made`);
}
// The Second Life layer sizes: the same output as the walk; approximate and maxLayers
{
  const reader = bufferReader(readFileSync(join(dataDir, 'sl_ladder_512.j2k')));
  const o = { discard: 2, format: 'part1', wholeFileBelow: 0 };
  const exact = await fetchImage(reader, o);
  const walked = await fetchImage(reader, { ...o, useLayerLadder: false });
  const approx = await fetchImage(reader, { ...o, approximate: true });
  const two = await fetchImage(reader, { ...o, maxLayers: 2 });
  checks++;
  if (!exact.layerLadder || exact.strategy !== 'ladder' || exact.layersKept !== 5) {
    fail(`ladder: ${exact.layerLadder} ${exact.strategy} ${exact.layersKept}`);
  }
  if (walked.layerLadder || Buffer.compare(Buffer.from(walked.data), Buffer.from(exact.data)) !== 0) {
    fail('ladder: output differs from the walk');
  }
  if (approx.layersKept !== 4 || approx.bytesRead >= exact.bytesRead) fail(`approximate: ${approx.layersKept}`);
  if (two.layersKept !== 2) fail(`maxLayers: ${two.layersKept}`);
}
// Errors come back as exceptions
try {
  await fetchImage(bufferReader(new Uint8Array(100)), { discard: 1 });
  fail('junk input did not throw');
} catch (e) {
  if (!/JPEG 2000/.test(e.message)) fail('unexpected message: ' + e.message);
}
try {
  await fetchImage(() => { throw new Error('network down'); }, { discard: 1 });
  fail('reader error did not throw');
} catch (e) {
  if (!/network down/.test(e.message)) fail('reader error lost: ' + e.message);
}
console.log(`node_test: ${checks} outputs compared, ${failures ? failures + ' failed' : 'all identical to native'}`);
process.exit(failures ? 1 : 0);
