#!/usr/bin/env python3
"""Tiny static file server with HTTP Range support (python's http.server lacks it). Usage: serve.py [port] [dir]"""
import http.server, os, re, sys, socketserver

class RangeHandler(http.server.SimpleHTTPRequestHandler):
    def end_headers(self):
        self.send_header("Accept-Ranges", "bytes")
        self.send_header("Access-Control-Allow-Origin", "*")
        self.send_header("Cache-Control", "no-store")
        super().end_headers()

    def do_GET(self):
        # /wait?ms=N delays its (tiny) response: test pages use it as an <img> to hold the load event
        if self.path == "/favicon.ico":
            self.send_response(204); self.end_headers(); return
        if self.path.startswith("/wait"):
            import time, urllib.parse
            q = urllib.parse.parse_qs(urllib.parse.urlparse(self.path).query)
            time.sleep(min(600, int(q.get("ms", ["1000"])[0]) / 1000.0))
            body = bytes.fromhex("89504e470d0a1a0a0000000d49484452000000010000000108060000001f15c4890000000d49444154789c63f8cfc0f01f0005000401bc03cb4b0000000049454e44ae426082")
            self.send_response(200); self.send_header("Content-Type", "image/png"); self.send_header("Content-Length", str(len(body))); self.end_headers(); self.wfile.write(body)
            return
        return super().do_GET()

    def send_head(self):
        path = self.translate_path(self.path)
        if os.path.isdir(path) or "Range" not in self.headers:
            return super().send_head()
        try:
            f = open(path, "rb")
        except OSError:
            self.send_error(404, "File not found")
            return None
        size = os.fstat(f.fileno()).st_size
        m = re.match(r"bytes=(\d*)-(\d*)", self.headers["Range"])
        if not m:
            f.close(); self.send_error(400, "Bad range"); return None
        start = int(m.group(1)) if m.group(1) else max(0, size - int(m.group(2)))
        end = int(m.group(2)) if m.group(1) and m.group(2) else size - 1
        end = min(end, size - 1)
        if start > end or start >= size:
            f.close()
            self.send_response(416)
            self.send_header("Content-Range", "bytes */%d" % size)
            self.end_headers()
            return None
        self.send_response(206)
        self.send_header("Content-Type", self.guess_type(path))
        self.send_header("Content-Range", "bytes %d-%d/%d" % (start, end, size))
        self.send_header("Content-Length", str(end - start + 1))
        self.end_headers()
        f.seek(start)
        self.range = (start, end - start + 1)
        return f

    def copyfile(self, source, outputfile):
        r = getattr(self, "range", None)
        if r is None:
            return super().copyfile(source, outputfile)
        remaining = r[1]
        while remaining > 0:
            chunk = source.read(min(1 << 20, remaining))
            if not chunk: break
            outputfile.write(chunk)
            remaining -= len(chunk)
        self.range = None

    def log_message(self, fmt, *args):
        if "-q" not in sys.argv: super().log_message(fmt, *args)

if __name__ == "__main__":
    args = [a for a in sys.argv[1:] if not a.startswith("-")]
    port = int(args[0]) if args else 8000
    if len(args) > 1: os.chdir(args[1])
    socketserver.ThreadingTCPServer.allow_reuse_address = True
    with socketserver.ThreadingTCPServer(("", port), RangeHandler) as httpd:
        print("serving %s on http://localhost:%d (Range supported)" % (os.getcwd(), port))
        httpd.serve_forever()
