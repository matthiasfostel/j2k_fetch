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
      const slot = { worker: w, busy: false };
      w.onmessage = (e) => this.#done(slot, e.data);
      w.onerror = (e) => this.#fail(slot, e.message || 'worker error');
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
    for (const slot of this.pool) {
      if (slot.busy || this.queue.length === 0) continue;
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
    const job = this.pending.get(slot.job);
    this.pending.delete(slot.job);
    slot.busy = false;
    if (job) job.reject(new Error(message));
    this.#pump();
  }
}
