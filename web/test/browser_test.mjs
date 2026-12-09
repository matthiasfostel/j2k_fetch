// Loads web/test/browser_test.html in headless Chromium (Playwright): module
// workers fetch test files cross-origin from tests/range_server.py, and the
// outputs must equal the native j2k_fetch's.
//   node web/test/browser_test.mjs <build/web dir> <tests/data dir> <native j2k_fetch>
// Needs Playwright (npm i playwright) and Chromium (npx playwright install chromium),
// or CHROME=/path/to/chrome.
import { spawn, execFileSync } from 'node:child_process';
import { createHash } from 'node:crypto';
import { readFileSync, copyFileSync, mkdtempSync } from 'node:fs';
import { createRequire } from 'node:module';
import { tmpdir } from 'node:os';
import { join, dirname, resolve } from 'node:path';
import { fileURLToPath } from 'node:url';

const here = dirname(fileURLToPath(import.meta.url));
const [webDir, dataDir, nativeTool] = process.argv.slice(2).map((p) => resolve(p));

let chromium;
try {
  ({ chromium } = await import('playwright'));
} catch {
  try {
    const globalRoot = execFileSync('npm', ['root', '-g']).toString().trim();
    ({ chromium } = createRequire(join(globalRoot, 'x.js'))('playwright'));
  } catch {
    console.log('browser_test: playwright not found, skipped');
    process.exit(77);
  }
}

// Serve the package and the test page from one folder
const staticDir = mkdtempSync(join(tmpdir(), 'j2kf-web-'));
for (const f of ['client.mjs', 'worker.mjs', 'j2k-fetch.mjs', 'j2k_fetch_wasm.mjs', 'j2k_fetch_wasm.wasm'])
  copyFileSync(join(webDir, f), join(staticDir, f));
copyFileSync(join(here, 'browser_test.html'), join(staticDir, 'browser_test.html'));

const server = spawn('python3', ['-I', join(here, '../../tests/range_server.py'), dataDir, '0', staticDir],
                     { stdio: ['ignore', 'pipe', 'inherit'] });
const port = await new Promise((ok, fail) => {
  server.stdout.on('data', (d) => {
    const m = /127\.0\.0\.1:(\d+)/.exec(String(d));
    if (m) ok(Number(m[1]));
  });
  server.on('exit', () => fail(new Error('server exited')));
});

let failures = 0;
const fail = (m) => { console.log('FAIL', m); failures++; };
const browser = await chromium.launch(process.env.CHROME ? { executablePath: process.env.CHROME } : {});
try {
  const page = await browser.newPage();
  page.on('console', (m) => { if (!/favicon|404/.test(m.text())) console.log('page:', m.text()); });
  page.on('pageerror', (e) => console.log('page error:', e.message));
  // Page on 127.0.0.1, data on localhost: a cross-origin fetch
  await page.goto(`http://127.0.0.1:${port}/static/browser_test.html?data=http://localhost:${port}`);
  await page.waitForFunction(() => document.title === 'done', null, { timeout: 60000 });
  const results = await page.evaluate(() => window.results);
  const tmp = mkdtempSync(join(tmpdir(), 'j2kf-'));
  for (const r of results) {
    const [mode, name] = r.path.split('/');
    if (mode === 'range') {
      // No CORS headers: the browser must refuse
      if (r.ok) fail(`${r.path}: fetched without CORS`);
      else if (!/blocked by CORS/.test(r.error)) fail(`${r.path}: unexpected error ${r.error}`);
      continue;
    }
    if (!r.ok) { fail(`${r.path}: ${r.error}`); continue; }
    const fmt = r.opts.format;
    const out = join(tmp, 'native.' + (fmt === 'jph' ? 'jph' : 'j2c'));
    execFileSync(nativeTool, [join(dataDir, name), '-d', String(r.opts.discard), '-o', out, '--whole-below', '0',
                              '--fixed', ...(fmt === 'part1' ? ['--part1'] : [])]);
    const want = createHash('sha256').update(readFileSync(out)).digest('hex');
    if (r.sha256 !== want) fail(`${r.path} d=${r.opts.discard} ${fmt}: differs from native`);
    if (mode === 'full' && name.startsWith('lrcp_7layers') && r.opts.discard >= 2 && !(r.bytesRead < r.sourceSize))
      fail(`${r.path}: read the whole file`);
    console.log(`  ${r.path} d=${r.opts.discard} ${fmt}: ${r.strategy}, ${r.bytesRead}/${r.sourceSize} bytes, ` +
                `${r.requests} requests`);
  }
} finally {
  await browser.close();
  server.kill();
}
console.log(`browser_test: ${failures ? failures + ' failed' : 'all match'}`);
process.exit(failures ? 1 : 0);
