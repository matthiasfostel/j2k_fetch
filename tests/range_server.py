"""A small HTTP server for tests, serving a folder in several modes that
imitate the servers and CDNs j2k_probe has to cope with. The first path
segment picks the mode:

  /full/<file>     Range (single and multipart), CORS for any origin with
                   Content-Range exposed, preflight allowing Range
  /range/<file>    Range, no CORS headers
  /norange/<file>  ignores Range and always sends the whole file (200)
  /cors-noexpose/<file>  Range and CORS, but Content-Range is not exposed
  /static/<file>   with a static folder (third argument): plain files, for
                   test pages and the WebAssembly package

Run on its own: python3 range_server.py <folder> [port] [static folder]
"""
import os
import re
import sys
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

MODES = {"full", "range", "norange", "cors-noexpose"}
TYPES = {".mjs": "text/javascript", ".js": "text/javascript", ".wasm": "application/wasm",
         ".html": "text/html; charset=utf-8", ".json": "application/json"}


def make_handler(root, static_root=None):
    class Handler(BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.1"

        def log_message(self, *args):
            pass

        def _resolve(self):
            parts = self.path.split("?", 1)[0].lstrip("/").split("/", 1)
            if len(parts) != 2 or parts[0] not in MODES:
                return None, None
            name = os.path.basename(parts[1])
            path = os.path.join(root, name)
            return parts[0], path if os.path.isfile(path) else None

        def _cors(self, mode):
            if mode in ("full", "cors-noexpose") and self.headers.get("Origin"):
                self.send_header("Access-Control-Allow-Origin", "*")
                if mode == "full":
                    self.send_header("Access-Control-Expose-Headers", "Content-Range, Accept-Ranges, Content-Length, ETag")

        def _send(self, status, headers, body, head_only=False):
            self.send_response(status)
            for k, v in headers:
                self.send_header(k, v)
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            if not head_only:
                self.wfile.write(body)

        def do_OPTIONS(self):
            mode, path = self._resolve()
            if mode is None:
                return self._send(404, [], b"")
            headers = []
            if mode in ("full", "cors-noexpose"):
                headers = [("Access-Control-Allow-Origin", "*"),
                           ("Access-Control-Allow-Methods", "GET, HEAD, OPTIONS"),
                           ("Access-Control-Allow-Headers", "Range"),
                           ("Access-Control-Max-Age", "600")]
            self._send(204 if headers else 405, headers, b"")

        def do_HEAD(self):
            self.do_GET(head_only=True)

        def do_GET(self, head_only=False):
            if static_root and self.path.startswith("/static/"):
                name = os.path.basename(self.path.split("?", 1)[0])
                path = os.path.join(static_root, name)
                if not os.path.isfile(path):
                    return self._send(404, [], b"not found")
                with open(path, "rb") as f:
                    body = f.read()
                ctype = TYPES.get(os.path.splitext(name)[1], "application/octet-stream")
                return self._send(200, [("Content-Type", ctype), ("Cache-Control", "no-store")], body, head_only)
            mode, path = self._resolve()
            if path is None:
                return self._send(404, [], b"not found")
            with open(path, "rb") as f:
                data = f.read()
            size = len(data)
            base = [("Content-Type", "image/jp2"), ("ETag", '"%x"' % size)]
            rng = self.headers.get("Range")
            if mode == "norange" or not rng:
                headers = base + ([("Accept-Ranges", "bytes")] if mode != "norange" else [])
                self.send_response(200)
                for k, v in headers:
                    self.send_header(k, v)
                self._cors(mode)
                self.send_header("Content-Length", str(size))
                self.end_headers()
                if not head_only:
                    try:
                        self.wfile.write(data)
                    except (BrokenPipeError, ConnectionResetError):
                        pass
                return
            m = re.fullmatch(r"bytes=(.+)", rng.strip())
            spans = []
            for part in (m.group(1).split(",") if m else []):
                a, _, b = part.strip().partition("-")
                if a == "":
                    n = int(b)
                    first, last = max(0, size - n), size - 1
                else:
                    first = int(a)
                    last = int(b) if b else size - 1
                    last = min(last, size - 1)
                if first < size and first <= last:
                    spans.append((first, last))
            if not spans:
                self.send_response(416)
                self.send_header("Content-Range", "bytes */%d" % size)
                self._cors(mode)
                self.send_header("Content-Length", "0")
                self.end_headers()
                return
            self.send_response(206)
            for k, v in base[1:] + [("Accept-Ranges", "bytes")] + (base[:1] if len(spans) == 1 else []):
                self.send_header(k, v)
            self._cors(mode)
            if len(spans) == 1:
                first, last = spans[0]
                body = data[first:last + 1]
                self.send_header("Content-Range", "bytes %d-%d/%d" % (first, last, size))
            else:
                boundary = "J2KFETCHBOUNDARY"
                chunks = []
                for first, last in spans:
                    chunks.append(("--%s\r\nContent-Type: image/jp2\r\nContent-Range: bytes %d-%d/%d\r\n\r\n"
                                   % (boundary, first, last, size)).encode() + data[first:last + 1] + b"\r\n")
                body = b"".join(chunks) + ("--%s--\r\n" % boundary).encode()
                self.send_header("Content-Type", "multipart/byteranges; boundary=" + boundary)
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            if not head_only:
                self.wfile.write(body)

    return Handler


class QuietServer(ThreadingHTTPServer):
    daemon_threads = True

    def handle_error(self, request, client_address):
        # Clients that stop reading early (as j2k_probe does when Range is
        # ignored) reset the connection; that is expected.
        if not isinstance(sys.exc_info()[1], (ConnectionResetError, BrokenPipeError)):
            super().handle_error(request, client_address)


def start(root, port=0, static_root=None):
    server = QuietServer(("127.0.0.1", port), make_handler(root, static_root))
    threading.Thread(target=server.serve_forever, daemon=True).start()
    return server


if __name__ == "__main__":
    srv = start(sys.argv[1], int(sys.argv[2]) if len(sys.argv) > 2 else 8000,
                sys.argv[3] if len(sys.argv) > 3 else None)
    print("serving %s on http://127.0.0.1:%d/{full,range,norange,cors-noexpose}/<file>"
          % (sys.argv[1], srv.server_address[1]), flush=True)
    threading.Event().wait()
