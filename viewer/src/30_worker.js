// ---------------------------------------------------------------- decode workers (embedded source)
// The worker decodes corto geometry and, for strip uploads, JPEG textures to raw RGBA pixels. Its source is this template plus the embedded corto wasm (see
// build.mjs), loaded through a Blob URL.

const WORKER_MAIN = String.raw`
'use strict';
function b64ToBytes(b64) {
    const bin = atob(b64);
    const out = new Uint8Array(bin.length);
    for (let i = 0; i < bin.length; i++) out[i] = bin.charCodeAt(i);
    return out;
}

// ---- corto (wasm)
const corto = (function () {
    let instance = null, heap = null;
    const env = {
        emscripten_notify_memory_growth: function () { heap = new Uint8Array(instance.exports.memory.buffer); },
        proc_exit: function () { return 52; },
    };
    const ready = WebAssembly.instantiate(b64ToBytes(CORTO_WASM_B64), { env: env, wasi_unstable: env, wasi_snapshot_preview1: env })
        .then(function (r) { instance = r.instance; if (instance.exports._start) instance.exports._start(); env.emscripten_notify_memory_growth(0); });
    function decode(bytes) {
        const ex = instance.exports;
        const malloc = ex.malloc, free = ex.free;
        const len = bytes.length;
        const sptr = malloc(len);
        heap.set(bytes, sptr);
        const dec = ex.newDecoder(len, sptr);
        const nvert = ex.nvert(dec), nface = ex.nface(dec);
        const hasNormal = ex.hasNormal(dec), hasColor = ex.hasColor(dec), hasUv = ex.hasUv(dec);
        let iptr = 0, pptr = 0, nptr = 0, cptr = 0, uptr = 0;
        if (nface) { iptr = malloc(nface * 6); ex.setIndex16(dec, iptr); }
        pptr = malloc(nvert * 12); ex.setPositions(dec, pptr);
        if (hasUv) { uptr = malloc(nvert * 8); ex.setUvs(dec, uptr); }
        if (hasNormal) { nptr = malloc(nvert * 6); ex.setNormals16(dec, nptr); }
        if (hasColor) { cptr = malloc(nvert * 4); ex.setColors(dec, cptr, 4); }
        ex.decode(dec);
        const out = { nvert: nvert, nface: nface };
        if (nface) out.index = new Uint16Array(heap.buffer.slice(iptr, iptr + nface * 6));
        out.position = new Float32Array(heap.buffer.slice(pptr, pptr + nvert * 12));
        if (hasUv) out.uv = new Float32Array(heap.buffer.slice(uptr, uptr + nvert * 8));
        if (hasNormal) out.normal = new Int16Array(heap.buffer.slice(nptr, nptr + nvert * 6));
        if (hasColor) out.color = new Uint8Array(heap.buffer.slice(cptr, cptr + nvert * 4));
        ex.deleteDecoder(dec);
        free(sptr); if (iptr) free(iptr); if (pptr) free(pptr); if (uptr) free(uptr); if (nptr) free(nptr); if (cptr) free(cptr);
        return out;
    }
    return { ready: ready, decode: decode };
})();

onmessage = function (e) {
    const msg = e.data;
    const reply = function (result, transfer) { result.id = msg.id; result.type = msg.type; postMessage(result, transfer || []); };
    const fail = function (err) { postMessage({ id: msg.id, type: msg.type, error: String(err && err.message ? err.message : err) }); };
    if (msg.type === 'corto') {
        corto.ready.then(function () {
            const g = corto.decode(new Uint8Array(msg.buffer));
            const transfer = [g.position.buffer];
            if (g.index) transfer.push(g.index.buffer);
            if (g.uv) transfer.push(g.uv.buffer);
            if (g.normal) transfer.push(g.normal.buffer);
            if (g.color) transfer.push(g.color.buffer);
            reply({ geometry: g }, transfer);
        }).catch(fail);
    } else if (msg.type === 'jpeg') {
        // decoded here, off the main thread, so the main thread only copies pixels to the GPU
        createImageBitmap(new Blob([msg.buffer], { type: 'image/jpeg' }), { imageOrientation: 'none', premultiplyAlpha: 'none', colorSpaceConversion: 'none' }).then(function (bmp) {
            const w = bmp.width, h = bmp.height;
            const ctx = new OffscreenCanvas(w, h).getContext('2d', { willReadFrequently: true });
            ctx.drawImage(bmp, 0, 0);
            bmp.close();
            const data = ctx.getImageData(0, 0, w, h).data;
            reply({ width: w, height: h, pixels: data.buffer }, [data.buffer]);
        }).catch(fail);
    } else if (msg.type === 'ping') {
        corto.ready.then(function () { reply({}); }).catch(fail);
    } else fail('unknown message type ' + msg.type);
};
`;

let _workerUrl = null;
function workerSourceUrl() {
    if (_workerUrl) return _workerUrl;
    const src = 'const CORTO_WASM_B64 = "' + CORTO_WASM_B64 + '";\n' + WORKER_MAIN;
    _workerUrl = URL.createObjectURL(new Blob([src], { type: 'application/javascript' }));
    return _workerUrl;
}

class WorkerPool {
    constructor(count, workerUrl, timeoutMs) {
        this.url = workerUrl || workerSourceUrl();
        this.timeoutMs = timeoutMs || 60000;
        this.workers = [];
        this.pending = new Map();
        this.nextId = 1;
        this.next = 0;
        for (let i = 0; i < Math.max(1, count); i++) this.workers.push(this._spawn());
    }
    _spawn() {
        const w = new Worker(this.url);
        w.onmessage = (e) => this._onMessage(w, e.data);
        w.onerror = (e) => { console.error('nxt-three.js worker error:', e.message || e); this._replace(w, new Error('worker error: ' + (e.message || e))); };
        w.jobs = new Set();
        return w;
    }
    // A worker that died (or hung past the timeout) is terminated and replaced; its jobs are rejected.
    _replace(w, err) {
        const i = this.workers.indexOf(w);
        if (i < 0) return;
        try { w.terminate(); } catch (e) { /* ignore */ }
        for (const id of w.jobs) {
            const p = this.pending.get(id);
            if (p) { this.pending.delete(id); clearTimeout(p.timer); p.reject(err); }
        }
        this.workers[i] = this._spawn();
    }
    _onMessage(w, msg) {
        const p = this.pending.get(msg.id);
        if (!p) return;
        this.pending.delete(msg.id);
        w.jobs.delete(msg.id);
        clearTimeout(p.timer);
        if (msg.error) p.reject(new Error(msg.error)); else p.resolve(msg);
    }
    post(msg, transfer) {
        return new Promise((resolve, reject) => {
            msg.id = this.nextId++;
            const w = this.workers[this.next++ % this.workers.length];
            const timer = setTimeout(() => { if (this.pending.has(msg.id)) this._replace(w, new Error('decode timed out')); }, this.timeoutMs);
            this.pending.set(msg.id, { resolve, reject, timer });
            w.jobs.add(msg.id);
            w.postMessage(msg, transfer || []);
        });
    }
    dispose() {
        for (const w of this.workers) w.terminate();
        this.workers = [];
        for (const p of this.pending.values()) { clearTimeout(p.timer); p.reject(new Error('worker pool disposed')); }
        this.pending.clear();
    }
}
