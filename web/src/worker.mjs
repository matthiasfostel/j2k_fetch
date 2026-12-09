// The worker side: receives { id, url, options }, answers
// { id, ok: true, result } (result.data's buffer is transferred) or
// { id, ok: false, error }. Sends { ready: true } once it has started.
import { fetchImage, loadModule } from './j2k-fetch.mjs';

loadModule().catch(() => {}); // a load error is reported by the first fetch
// The imports above succeeded: tell the page this worker is running
self.postMessage({ ready: true });
self.onmessage = async (event) => {
  const { id, url, options } = event.data;
  try {
    const result = await fetchImage(url, options || {});
    self.postMessage({ id, ok: true, result }, [result.data.buffer]);
  } catch (e) {
    self.postMessage({ id, ok: false, error: String(e && e.message ? e.message : e) });
  }
};
