#!/usr/bin/env python3
"""Drives the viewer test page in headless Chrome over the DevTools protocol (stdlib only).

usage: headless.py URL [--out shot.png] [--timeout 120] [--chrome google-chrome]
Prints the page's window.__nxtTest summary as JSON and console errors; exit code 1 on errors/timeout.
"""
import base64, json, os, shutil, socket, struct, subprocess, sys, tempfile, time, urllib.request, argparse, hashlib

class WS:
    def __init__(self, url):
        assert url.startswith("ws://")
        rest = url[5:]
        host, path = rest.split("/", 1)
        h, p = host.split(":")
        self.s = socket.create_connection((h, int(p)))
        key = base64.b64encode(os.urandom(16)).decode()
        req = ("GET /%s HTTP/1.1\r\nHost: %s\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Key: %s\r\nSec-WebSocket-Version: 13\r\n\r\n" % (path, host, key)).encode()
        self.s.sendall(req)
        resp = b""
        while b"\r\n\r\n" not in resp:
            chunk = self.s.recv(4096)
            if not chunk: raise RuntimeError("websocket handshake failed")
            resp += chunk
        if b" 101 " not in resp.split(b"\r\n")[0]: raise RuntimeError("websocket handshake rejected: " + resp.decode(errors="replace")[:200])
        self.buf = resp.split(b"\r\n\r\n", 1)[1]
        self.s.settimeout(0.05)
    def send(self, text):
        data = text.encode()
        mask = os.urandom(4)
        hdr = bytearray([0x81])
        n = len(data)
        if n < 126: hdr.append(0x80 | n)
        elif n < 65536: hdr.append(0x80 | 126); hdr += struct.pack(">H", n)
        else: hdr.append(0x80 | 127); hdr += struct.pack(">Q", n)
        masked = bytes(b ^ mask[i % 4] for i, b in enumerate(data))
        self.s.sendall(bytes(hdr) + mask + masked)
    def _fill(self, n):
        while len(self.buf) < n:
            try: chunk = self.s.recv(1 << 20)
            except socket.timeout: return False
            if not chunk: raise RuntimeError("websocket closed")
            self.buf += chunk
        return True
    def recv(self):
        """Returns one text message (reassembling fragmented frames) or None if nothing complete is available."""
        while True:
            m = self._frame()
            if m is None: return None
            op, fin, payload = m
            if op == 9: self.s.sendall(bytes([0x8A, 0x80]) + b"\0\0\0\0"); continue
            if op == 1: self.frag = payload
            elif op == 0: self.frag = getattr(self, "frag", b"") + payload
            else: continue
            if fin:
                text = self.frag.decode(); self.frag = b""
                return text
    def _frame(self):
        if not self._fill(2): return None
        b0, b1 = self.buf[0], self.buf[1]
        op = b0 & 0x0F
        fin = bool(b0 & 0x80)
        n = b1 & 0x7F
        off = 2
        if n == 126:
            if not self._fill(4): return None
            n = struct.unpack(">H", self.buf[2:4])[0]; off = 4
        elif n == 127:
            if not self._fill(10): return None
            n = struct.unpack(">Q", self.buf[2:10])[0]; off = 10
        if not self._fill(off + n): return None
        payload = self.buf[off:off + n]
        self.buf = self.buf[off + n:]
        if os.environ.get("NXT_WS_DEBUG"): print("ws frame op=%d fin=%d len=%d" % (op, fin, n), file=sys.stderr)
        return op, fin, payload

class CDP:
    def __init__(self, ws):
        self.ws = ws; self.next = 1; self.events = []; self.replies = {}
    def call(self, method, params=None, timeout=30):
        mid = self.next; self.next += 1
        self.ws.send(json.dumps({"id": mid, "method": method, "params": params or {}}))
        t0 = time.time()
        while time.time() - t0 < timeout:
            self.pump()
            if mid in self.replies: return self.replies.pop(mid)
        raise RuntimeError("timeout waiting for " + method)
    def pump(self):
        while True:
            m = self.ws.recv()
            if m is None: return
            d = json.loads(m)
            if "id" in d: self.replies[d["id"]] = d
            else: self.events.append(d)
    def eval(self, expr):
        r = self.call("Runtime.evaluate", {"expression": expr, "returnByValue": True})
        res = r.get("result", {}).get("result", {})
        if "exceptionDetails" in r.get("result", {}): raise RuntimeError(str(r["result"]["exceptionDetails"].get("text")))
        return res.get("value")

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("url"); ap.add_argument("--out", default=""); ap.add_argument("--timeout", type=float, default=120); ap.add_argument("--chrome", default="google-chrome")
    ap.add_argument("--settle", type=float, default=3.0, help="seconds of stability (no pending) before finishing")
    ap.add_argument("--port", type=int, default=9333)
    ap.add_argument("--print-every", type=float, default=0, help="print the state every N seconds while waiting")
    ap.add_argument("--js", default="", help="JS expression evaluated after the model settles, before the screenshot (e.g. reposition window.__cam)")
    a = ap.parse_args()
    profile = tempfile.mkdtemp(prefix="nxt-headless-profile-")
    proc = subprocess.Popen([a.chrome, "--headless=new", "--no-sandbox", "--disable-dev-shm-usage", "--disable-extensions", "--user-data-dir=" + profile,
                             "--use-angle=swiftshader", "--enable-unsafe-swiftshader", "--ignore-gpu-blocklist", "--window-size=1280,800",
                             "--remote-debugging-port=%d" % a.port, "about:blank"], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    errors = []
    try:
        targets = None
        for _ in range(100):
            try:
                targets = json.load(urllib.request.urlopen("http://127.0.0.1:%d/json/list" % a.port, timeout=1)); break
            except Exception: time.sleep(0.2)
        if not targets: raise RuntimeError("chrome did not start")
        page = [t for t in targets if t.get("type") == "page"][0]
        cdp = CDP(WS(page["webSocketDebuggerUrl"]))
        cdp.call("Runtime.enable"); cdp.call("Page.enable"); cdp.call("Log.enable")
        cdp.call("Page.navigate", {"url": a.url})
        t0 = time.time(); stable_since = None; last = None
        while time.time() - t0 < a.timeout:
            time.sleep(0.5)
            cdp.pump()
            for e in cdp.events:
                if e["method"] == "Runtime.consoleAPICalled" and e["params"]["type"] in ("error", "warning"):
                    errors.append(" ".join(str(x.get("value", x.get("description", ""))) for x in e["params"]["args"]))
                elif e["method"] == "Runtime.exceptionThrown":
                    errors.append(e["params"]["exceptionDetails"].get("exception", {}).get("description", e["params"]["exceptionDetails"].get("text")))
                elif e["method"] == "Log.entryAdded" and e["params"]["entry"]["level"] == "error":
                    errors.append(e["params"]["entry"]["text"])
            cdp.events.clear()
            try: state = cdp.eval("JSON.stringify(window.__nxtTest || null)")
            except Exception as ex:
                state = None
                print("poll:", ex, file=sys.stderr)
            st = json.loads(state) if state else None
            last = st
            if a.print_every and st and int((time.time() - t0) / a.print_every) != int((time.time() - t0 - 0.5) / a.print_every):
                print("t=%.0f" % (time.time() - t0), json.dumps({k: st.get(k) for k in ("resident", "visible", "pending", "triangles")}), "requests=%s" % (st.get("debug") or {}).get("requests"), file=sys.stderr)
            if st and st.get("ready") and st.get("pending") == 0 and st.get("frames", 0) > 30 and not (st.get("status") and st["status"][1] > 0):
                if stable_since is None: stable_since = time.time()
                elif time.time() - stable_since >= a.settle: break
            else: stable_since = None
            if st and st.get("errors"): break
        print(json.dumps({"state": last, "errors": errors, "elapsed": round(time.time() - t0, 1)}))
        sys.stdout.flush()
        if a.js:
            try:
                cdp.eval(a.js)
                t1 = time.time(); stable_since = None
                while time.time() - t1 < a.timeout / 2:   # wait for the cut to re-settle at the new viewpoint
                    time.sleep(0.5)
                    try: st = json.loads(cdp.eval("JSON.stringify(window.__nxtTest || null)") or "null")
                    except Exception: st = None
                    if st: last = st
                    if st and st.get("pending") == 0:
                        if stable_since is None: stable_since = time.time()
                        elif time.time() - stable_since >= a.settle: break
                    else: stable_since = None
                print(json.dumps({"state_after_js": last}))
                sys.stdout.flush()
            except Exception as ex:
                print("--js failed:", ex, file=sys.stderr)
        if a.out:
            try:
                cdp.eval("window.__nxtTest.stop = true; 1")
                time.sleep(1.0)
                cdp.eval("1+1")
                r = cdp.call("Page.captureScreenshot", {"format": "jpeg", "quality": 80}, timeout=60)
                data = "data:image/jpeg;base64," + r["result"]["data"]
                open(a.out, "wb").write(base64.b64decode(data.split(",", 1)[1]))
                a.out = ""
            except Exception as ex:
                print("Page.captureScreenshot failed:", ex)
        if a.out:
            try:
                data = cdp.eval("(function(){const c=document.querySelector('canvas'); if(!c) return null; const o=document.createElement('canvas'); o.width=Math.min(c.width,960); o.height=Math.round(c.height*o.width/c.width); o.getContext('2d').drawImage(c,0,0,o.width,o.height); return o.toDataURL('image/jpeg',0.85);})()")
                if data: open(a.out, "wb").write(base64.b64decode(data.split(",", 1)[1]))
            except Exception as ex:
                print("screenshot failed:", ex)
        return 0 if last and last.get("ready") and last.get("pending") == 0 and not errors and not last.get("errors") else 1
    finally:
        proc.terminate()
        try: proc.wait(5)
        except Exception: proc.kill()
        shutil.rmtree(profile, ignore_errors=True)

if __name__ == "__main__":
    sys.exit(main())
