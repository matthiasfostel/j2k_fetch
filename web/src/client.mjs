// The page side: a pool of workers, each fetching one image at a time.
//
//   import { J2kFetcher } from './client.mjs';
//   const fetcher = new J2kFetcher({ workers: 4 });
//   const r = await fetcher.fetch(url, { discard: 2 });   // r.data: HTJ2K bytes
export class J2kFetcher {
  constructor({ workers = 2, workerUrl = new URL('./worker.mjs', import.meta.url) } = {}) {
    this.pool = [];
    this.queue = [];
    this.pending = new Map();
    this.nextId = 1;
    for (let i = 0; i < Math.max(1, workers); i++) {
      const w = new Worker(workerUrl, { type: 'module' });
      const slot = { worker: w, busy: false, ready: false, dead: false };
      w.onmessage = (e) => (e.data && e.data.ready ? (slot.ready = true) : this.#done(slot, e.data));
      w.onmessageerror = () => this.#fail(slot, 'could not read the worker\'s answer');
      w.onerror = (e) => {
        e.preventDefault?.();
        if (!slot.ready) {
          // The worker did not start (a module that failed to load or parse).
          // Some browsers give no message and log nothing, so say what to check.
          slot.dead = true;
          this.startError = `the j2k-fetch worker could not start (${e.message || 'no details from the browser'}): ` +
            `check that ${workerUrl} and the files next to it (j2k-fetch.mjs, j2k_fetch_wasm.mjs, .wasm) ` +
            'load over http(s), and that the browser supports module workers';
        }
        this.#fail(slot, e.message || this.startError || 'worker error');
      };
      this.pool.push(slot);
    }
  }

  /** Resolves to the result of fetchImage() in j2k-fetch.mjs. */
  fetch(url, options = {}) {
    return new Promise((resolve, reject) => {
      this.queue.push({ id: this.nextId++, url: String(url), options, resolve, reject });
      this.#pump();
    });
  }

  terminate() {
    for (const s of this.pool) s.worker.terminate();
    for (const job of this.pending.values()) job.reject(new Error('terminated'));
    for (const job of this.queue) job.reject(new Error('terminated'));
    this.pool = [];
    this.queue = [];
    this.pending.clear();
  }

  #pump() {
    if (this.pool.length && this.pool.every((s) => s.dead)) {
      for (const job of this.queue.splice(0)) job.reject(new Error(this.startError));
      return;
    }
    for (const slot of this.pool) {
      if (slot.busy || slot.dead || this.queue.length === 0) continue;
      const job = this.queue.shift();
      slot.busy = true;
      slot.job = job.id;
      this.pending.set(job.id, job);
      slot.worker.postMessage({ id: job.id, url: job.url, options: job.options });
    }
  }

  #done(slot, msg) {
    const job = this.pending.get(msg.id);
    this.pending.delete(msg.id);
    slot.busy = false;
    if (job) msg.ok ? job.resolve(msg.result) : job.reject(new Error(msg.error));
    this.#pump();
  }

  #fail(slot, message) {
    const job = slot.busy ? this.pending.get(slot.job) : undefined;
    if (job) this.pending.delete(slot.job);
    slot.busy = false;
    if (job) job.reject(new Error(slot.dead ? this.startError : message));
    this.#pump();
  }
}
