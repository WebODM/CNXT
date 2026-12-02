// ---------------------------------------------------------------- NXTObject

const DEFAULTS = {
    renderer: null,        // used for the viewport size (else window.innerWidth); also picked up on first render
    material: null,
    targetError: 2.0,      // Nexus units: ~ half the projected size in pixels (2 ≈ 4 px)
    maxError: 15,
    minFps: 15,
    cacheSize: 1024 * (1 << 20),   // GPU bytes of resident nodes (JPEG textures decode to RGBA8: ~85 MB per 4096² node)
    drawBudget: 5 * (1 << 20),
    maxPending: 4,
    inflightTime: 0.5,
    abortDelay: 200,
    maxRetries: 3,
    maxBlocked: 30,
    workers: 2,
    workerUrl: null,
    colorSpace: 'srgb',    // 'srgb' | 'linear'
    indexBytes: 65536,     // speculative size of the first request (header + metadata + index)
    anisotropy: 0,
    stripUploads: false,
    uploadBudget: 2 * (1 << 20),
    cropVertices: null,
    fadeTime: 1000,        // ms: refining nodes fade in over their parent, coarsening nodes fade out over it
    onLoad: null, onError: null, onUpdate: null,
};

let _sharedPool = null, _sharedPoolUsers = 0;
const _cropInv = new THREE.Matrix4(), _cropVec = new THREE.Vector3();

function addCropShader(shader, count, uniform) {
    const n = count + 1;
    shader.uniforms.nxtCropVertices = uniform;
    shader.vertexShader = 'varying vec2 vNxtCrop;\n' + shader.vertexShader.replace('#include <begin_vertex>', '#include <begin_vertex>\n\tvNxtCrop = transformed.xy;');
    shader.fragmentShader = 'varying vec2 vNxtCrop;\n' +
        'uniform vec2 nxtCropVertices[' + n + '];\n' +
        'bool nxtInCrop(vec2 p) {\n' +
        '\tbool c = false;\n' +
        '\tfor (int i = 1; i < ' + n + '; i++) {\n' +
        '\t\tvec2 a = nxtCropVertices[i - 1], b = nxtCropVertices[i];\n' +
        '\t\tif ((b.y > p.y) != (a.y > p.y) && p.x < (a.x - b.x) * (p.y - b.y) / (a.y - b.y) + b.x) c = !c;\n' +
        '\t}\n' +
        '\treturn c;\n' +
        '}\n' +
        shader.fragmentShader.replace('void main() {', 'void main() {\n\tif (!nxtInCrop(vNxtCrop)) discard;');
}

class NXTObject extends THREE.LOD {
    constructor(url, options) {
        super();
        this.type = 'NXTObject';
        this.isNXTObject = true;
        this.url = url;
        this.options = Object.assign({}, DEFAULTS, options || {});
        this.autoUpdate = true;
        this.frustumCulled = false;
        this.metadata = null;
        this.header = null;
        this.mesh = null;                 // parsed index tables
        this.status = null;               // per node: 0 absent, 1 loading, 2 ready, 3 failed
        this.nodes = new Map();           // id -> { mesh, geometry, material, texture, bytes, error }
        this.cacheBytes = 0;
        this.currentError = this.options.targetError;
        this._pending = 0;
        this._inflight = new Map();
        this._inflightBytes = 0;
        this._downloading = 0;
        this._rate = 0;
        this._uploads = [];
        this._viewKey = new Float64Array(32);
        this._viewChangedAt = 0;
        this._lastFrameTime = 0;
        this._frameId = -1;
        this._fps = 60;
        this._disposed = false;
        this.fading = false;
        this._renderer = this.options.renderer || null;
        this._material = this.options.material || null;
        this._lastErrors = null;
        this._pool = null;
        this._debugCamera = null;                     // when set, the traversal sees this camera instead of the render camera
        this.debugInfo = { events: [], lastStop: null, candidates: [], cut: null, stamp: 0 };
        this._crop = null;
        this._cropUniform = { value: new Float32Array(0) };
        this.cropVertices = this.options.cropVertices;
        this.ready = this._load();
        this.ready.catch(() => {});
    }

    // ------------------------------------------------------------ loading

    _load() {
        const url = this.url, o = this.options;
        const ctrl = typeof AbortController !== 'undefined' ? new AbortController() : null;
        this._headAbort = ctrl;
        return fetchRange(url, 0, o.indexBytes, ctrl && ctrl.signal).then(buf => {
            const h = parseHeader(buf);
            if (!h) return fetchRange(url, 0, 1 << 20, ctrl && ctrl.signal).then(b2 => [parseHeader(b2), b2]);
            return [h, buf];
        }).then(([h, buf]) => {
            if (!h) throw new Error('header/metadata larger than 1 MB');
            if (buf.byteLength >= h.indexEnd) return [h, buf, h.indexOffset];
            return fetchRange(url, h.indexOffset, h.indexEnd, ctrl && ctrl.signal).then(b2 => [h, b2, 0]);
        }).then(([h, buf, off]) => {
            if (this._disposed) throw new Error('disposed');
            this.header = h;
            this.metadata = h.metadata;
            this.mesh = parseIndex(h, buf, off);
            this.mesh.nodesCount = h.nodesCount;
            this.status = new Uint8Array(h.nodesCount);
            this.status[this.mesh.sink] = 3;   // never requested
            const s = h.sphere;
            this.boundingSphere = new THREE.Sphere(new THREE.Vector3(s[0], s[1], s[2]), s[3]);
            if (o.onLoad) o.onLoad(this, this.metadata);
            return this.metadata;
        }).catch(err => {
            if (o.onError) o.onError(err);
            throw err;
        });
    }

    _workerPool() {
        if (this._pool) return this._pool;
        if (!_sharedPool) _sharedPool = new WorkerPool(this.options.workers, this.options.workerUrl);
        _sharedPoolUsers++;
        this._pool = _sharedPool;
        return this._pool;
    }

    _request(id) {
        const m = this.mesh, h = this.header;
        if (this.status[id] !== 0 || this._disposed) return;
        this.status[id] = 1;
        this._pending++;
        this._requestCount = (this._requestCount || 0) + 1;
        const ctrl = typeof AbortController !== 'undefined' ? new AbortController() : null;
        const start = m.noffset[id], end = m.rangeEnd[id];
        const contiguous = m.ntex[id] >= 0 && m.rangeEnd[id] > m.noffset[id + 1] - 1 && m.textures[m.ntex[id]] >= start && m.textures[m.ntex[id]] < end;
        const psize = m.payloadSize[id];
        const req = { ctrl, bytes: m.payloadSize[id] + m.texSize[id], first: 0, downloading: true, dead: false };
        this._inflight.set(id, req);
        this._inflightBytes += req.bytes;
        this._downloading++;
        const p = fetchRange(this.url, start, end, ctrl && ctrl.signal, req).then(buf => {
            const payload = buf.slice(0, psize);
            let texBuf = null;
            if (m.ntex[id] >= 0) {
                if (contiguous) texBuf = buf.slice(m.textures[m.ntex[id]] - start, m.textures[m.ntex[id]] - start + m.texSize[id]);
                else return fetchRange(this.url, m.textures[m.ntex[id]], m.textures[m.ntex[id]] + m.texSize[id], ctrl && ctrl.signal).then(tb => [payload, tb]);
            }
            return [payload, texBuf];
        }).then(([payload, texBuf]) => {
            if (req.dead) throw new Error('aborted');
            this._downloaded(req);
            if (this.status[id] !== 1) throw new Error('aborted');
            return Promise.all([this._decodeGeometry(id, payload), texBuf ? this._decodeTexture(id, texBuf) : null]);
        }).then(([geometry, texture]) => {
            if (req.dead || this.status[id] !== 1) { geometry.dispose(); if (texture) texture.dispose(); throw new Error('aborted'); }
            this._createNode(id, geometry, texture);
            this.status[id] = 2;
        }).catch(err => {
            if (req.dead) return;
            if (req.downloading) this._downloaded(req, true);
            if (this.status[id] === 1) {
                this.status[id] = 3;
                if (!this._retries) this._retries = new Map();
                const tries = (this._retries.get(id) || 0) + 1;
                this._retries.set(id, tries);
                console.error('nxt-three.js: node ' + id + ' failed (attempt ' + tries + '): ' + (err && err.message ? err.message : err));
                // retry a few times after a cooldown, then leave the node failed (its parent keeps drawing the area)
                if (!this._disposed && tries < this.options.maxRetries) setTimeout(() => { if (this.status[id] === 3) this.status[id] = 0; }, 5000 * tries);
            }
        }).then(() => {
            if (req.dead) return;
            this._pending--;
            this._inflight.delete(id);
            if (this.options.onUpdate) this.options.onUpdate(this);
        });
        return p;
    }

    _downloaded(req, failed) {
        req.downloading = false;
        this._inflightBytes -= req.bytes;
        const conc = this._downloading;
        this._downloading--;
        const dt = performance.now() - req.first;
        if (failed || !req.first || dt <= 0 || req.bytes < 65536) return;
        const sample = req.bytes * conc / dt;
        this._rate = this._rate ? this._rate * 0.7 + sample * 0.3 : sample;
    }

    _decodeGeometry(id, payload) {
        const h = this.header, m = this.mesh;
        const nv = m.nvertices[id], nf = m.nfaces[id];
        const build = (position, uv, normal, color, index) => {
            const g = new THREE.BufferGeometry();
            g.setAttribute('position', new THREE.BufferAttribute(position, 3));
            if (uv) g.setAttribute('uv', new THREE.BufferAttribute(uv, 2));
            if (normal) g.setAttribute('normal', new THREE.BufferAttribute(normal, 3, true));
            if (color) g.setAttribute('color', new THREE.BufferAttribute(color, 4, true));
            if (index) g.setIndex(new THREE.BufferAttribute(index, 1));
            const s = m.nspheres, o = id * 5;
            g.boundingSphere = new THREE.Sphere(new THREE.Vector3(s[o], s[o + 1], s[o + 2]), s[o + 4]);
            return g;
        };
        if (!h.compressed) {
            let off = 0;
            const position = new Float32Array(payload, off, nv * 3); off += nv * 12;
            let uv = null, normal = null, color = null;
            if (h.vertex.uv) { uv = new Float32Array(payload, off, nv * 2); off += nv * 8; }
            if (h.vertex.normal) { normal = new Int16Array(payload, off, nv * 3); off += nv * 6; }
            if (h.vertex.color) { color = new Uint8Array(payload, off, nv * 4); off += nv * 4; }
            const index = h.face.index ? new Uint16Array(payload, nv * h.vsize, nf * 3) : null;
            return Promise.resolve(build(position, uv, normal, color, index));
        }
        return this._workerPool().post({ type: 'corto', buffer: payload }, [payload]).then(r => {
            const g = r.geometry;
            if (g.nvert !== nv || g.nface !== nf) throw new Error('decoded node size mismatch');
            return build(g.position, g.uv || null, g.normal || null, g.color || null, g.index || null);
        });
    }

    _decodeTexture(id, texBuf) {
        const srgb = this.options.colorSpace === 'srgb';
        const whole = () => makeImageTexture(new Blob([texBuf], { type: 'image/jpeg' }), srgb);
        const r = this._renderer;
        if (!(this.options.stripUploads && r && r.capabilities && r.capabilities.isWebGL2 && typeof OffscreenCanvas !== 'undefined')) return whole();
        return this._workerPool().post({ type: 'jpeg', buffer: texBuf })
            .then(res => this._uploadTexture(id, new Uint8Array(res.pixels), res.width, res.height), () => whole());
    }

    _uploadTexture(id, pixels, width, height) {
        return new Promise((resolve, reject) => {
            const tex = new THREE.Texture();
            tex.image = { width, height };
            tex.flipY = false;
            tex.generateMipmaps = true;
            tex.minFilter = THREE.LinearMipmapLinearFilter;
            tex.magFilter = THREE.LinearFilter;
            applyColorSpace(tex, this.options.colorSpace === 'srgb');
            this._uploads.push({ id, tex, pixels, width, height, row: 0, gl: null, resolve, reject });
        });
    }

    _uploadStep() {
        const r = this._renderer;
        if (!r || !this._uploads.length) return;
        const gl = r.getContext();
        let budget = this.options.stripUploads && this.options.uploadBudget > 0 ? this.options.uploadBudget : Infinity;
        while (this._uploads.length && budget > 0) {
            const u = this._uploads[0];
            if (this.status[u.id] !== 1 || this._disposed) { this._uploads.shift(); this._dropUpload(u); continue; }
            if (!u.gl) {
                u.gl = gl.createTexture();
                r.state.bindTexture(gl.TEXTURE_2D, u.gl);
                gl.texStorage2D(gl.TEXTURE_2D, Math.floor(Math.log2(Math.max(u.width, u.height))) + 1, gl.RGBA8, u.width, u.height);
                gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MIN_FILTER, gl.LINEAR_MIPMAP_LINEAR);
                gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MAG_FILTER, gl.LINEAR);
                gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_S, gl.CLAMP_TO_EDGE);
                gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_WRAP_T, gl.CLAMP_TO_EDGE);
                const aniso = r.extensions.get('EXT_texture_filter_anisotropic');
                if (aniso) {
                    u.tex.anisotropy = this.options.anisotropy || r.capabilities.getMaxAnisotropy();
                    gl.texParameterf(gl.TEXTURE_2D, aniso.TEXTURE_MAX_ANISOTROPY_EXT, u.tex.anisotropy);
                }
            } else r.state.bindTexture(gl.TEXTURE_2D, u.gl);
            gl.pixelStorei(gl.UNPACK_FLIP_Y_WEBGL, false);
            gl.pixelStorei(gl.UNPACK_PREMULTIPLY_ALPHA_WEBGL, false);
            gl.pixelStorei(gl.UNPACK_ALIGNMENT, 4);
            const rows = Math.min(u.height - u.row, Math.max(1, Math.floor(budget / (u.width * 4))));
            gl.texSubImage2D(gl.TEXTURE_2D, 0, 0, u.row, u.width, rows, gl.RGBA, gl.UNSIGNED_BYTE, u.pixels.subarray(u.row * u.width * 4, (u.row + rows) * u.width * 4));
            u.row += rows;
            budget -= rows * u.width * 4;
            if (u.row < u.height) continue;
            gl.generateMipmap(gl.TEXTURE_2D);
            this._uploads.shift();
            u.pixels = null;
            const props = r.properties.get(u.tex);
            props.__webglInit = true;
            props.__webglTexture = u.gl;
            const glTex = u.gl;
            u.tex.addEventListener('dispose', () => { gl.deleteTexture(glTex); r.properties.remove(u.tex); });
            u.resolve(u.tex);
        }
    }

    _dropUpload(u) {
        if (u.gl) this._renderer.getContext().deleteTexture(u.gl);
        u.pixels = null;
        u.reject(new Error('aborted'));
    }

    _baseMaterial() {
        if (!this._material) {
            const h = this.header;
            const params = {};
            if (h.vertex.color) params.vertexColors = true;
            this._material = h.vertex.uv ? new THREE.MeshBasicMaterial(params) : new THREE.MeshLambertMaterial(params);
        }
        return this._material;
    }

    _nodeMaterial(base, texture) {
        const mat = base.clone();
        const self = this;
        mat.onBeforeCompile = function (shader, renderer) {
            base.onBeforeCompile.call(this, shader, renderer);
            if (self._crop) addCropShader(shader, self._crop.length, self._cropUniform);
        };
        mat.customProgramCacheKey = function () {
            return base.customProgramCacheKey() + '|nxtcrop' + (self._crop ? self._crop.length : 0);
        };
        if (texture) { mat.map = texture; mat.needsUpdate = true; }
        return mat;
    }

    _updateCrop() {
        const c = this._crop;
        if (!c) return;
        const v = this._cropUniform.value;
        _cropInv.copy(this.matrixWorld).invert();
        for (let i = 0; i < c.length; i++) {
            _cropVec.set(c[i].x, c[i].y, 0).applyMatrix4(_cropInv);
            v[(i + 1) * 2] = _cropVec.x;
            v[(i + 1) * 2 + 1] = _cropVec.y;
        }
        v[0] = v[c.length * 2];
        v[1] = v[c.length * 2 + 1];
    }

    _createNode(id, geometry, texture) {
        const mat = this._nodeMaterial(this._baseMaterial(), texture);
        const mesh = new THREE.Mesh(geometry, [mat]);
        mesh.name = 'nxt-node-' + id;
        mesh.frustumCulled = true;   // geometry.boundingSphere holds the node's tight sphere
        mesh.visible = false;
        mesh.matrixAutoUpdate = false;
        const self = this;
        mesh.raycast = function (raycaster, intersects) { if (this.visible) THREE.Mesh.prototype.raycast.call(this, raycaster, intersects); };
        let anisoSet = !texture;
        mesh.onBeforeRender = function (renderer) {
            if (!self._renderer) self._renderer = renderer;
            if (!anisoSet) { texture.anisotropy = self.options.anisotropy || renderer.capabilities.getMaxAnisotropy(); anisoSet = true; }
        };
        const bytes = geometry.attributes.position.count * this.header.vsize + (geometry.index ? geometry.index.count * 2 : 0) + (texture ? this._textureBytes(texture) : 0);
        this.nodes.set(id, { mesh, geometry, material: mat, texture, bytes, error: 0, alpha: 0 });
        this.cacheBytes += bytes;
        this.add(mesh);
    }

    _textureBytes(t) {
        const img = t.image;
        return img && img.width ? img.width * img.height * 4 * 1.34 : 0;   // RGBA8 + mip chain
    }

    _evict(id) {
        const n = this.nodes.get(id);
        if (!n) return;
        this.remove(n.mesh);
        n.geometry.dispose();
        n.material.dispose();
        if (n.texture) n.texture.dispose();
        this.cacheBytes -= n.bytes;
        this.nodes.delete(id);
        this.status[id] = 0;
    }

    // ------------------------------------------------------------ per-frame

    _viewportWidth() {
        const r = this._renderer;
        if (r && r.getDrawingBufferSize) { const v = r.getDrawingBufferSize(new THREE.Vector2()); if (v.x > 0) return v.x; }
        if (typeof window !== 'undefined') return window.innerWidth * (window.devicePixelRatio || 1);
        return 1024;
    }

    _adaptError() {
        const now = (typeof performance !== 'undefined' ? performance.now() : Date.now());
        const r = this._renderer;
        if (r && r.info && r.info.render) {
            if (r.info.render.frame === this._frameId) return false;   // same frame (XR / multiple cameras)
            this._frameId = r.info.render.frame;
        }
        if (this._lastFrameTime > 0) {
            const dt = now - this._lastFrameTime;
            if (dt < 0.5) return false;
            const fps = 1000 / dt;
            this._fps = this._fps * 0.9 + fps * 0.1;
            const o = this.options;
            if (o.minFps > 0) {
                if (this._fps < o.minFps) this.currentError *= 1.05; else this.currentError *= 0.95;
                this.currentError = Math.max(o.targetError, Math.min(o.maxError, this.currentError));
            } else this.currentError = o.targetError;
        }
        this._lastFrameTime = now;
        return true;
    }

    update(camera) {
        if (!this.mesh || this._disposed) return;
        this._updateCrop();
        const newFrame = this._adaptError();
        if (!this._traversal) { this._traversal = new Traversal(); this._traversal.maxBlocked = this.options.maxBlocked; this._traversal.drawBudget = this.options.drawBudget; }
        const t = this._traversal;
        const cam = this._debugCamera || camera;      // a locked debug camera freezes what the mechanism "sees"
        _tmpMat.multiplyMatrices(cam.matrixWorldInverse, this.matrixWorld);
        t.updateView(cam.projectionMatrix, _tmpMat, this._viewportWidth());
        const res = t.traverse(this.mesh, this.status, this.currentError);
        this._trackView(_tmpMat, cam.projectionMatrix);
        this._lastErrors = res.errors;
        if (this.options.debug) { this.debugInfo.cut = res; this.debugInfo.candidates = res.candidates.slice(0, 32); this.debugInfo.stamp = Date.now(); }
        // Hold the first render until EVERY root is resident: partial root tiles popping in one by
        // one look broken, so nothing is drawn until the whole coarse model can appear at once.
        // Loading keeps running below; failed roots (status 3) do not hold the render hostage.
        if (this.initialLoad().ready) this._applyCut(res.selected);
        else for (const [, n] of this.nodes) n.mesh.visible = false;
        if (newFrame) { this._uploadStep(); this._schedule(res); }
    }

    // On-the-wire bytes (payload + texture blob) of the root nodes — everything that must download
    // before the first render — and how much of it is already resident.
    initialLoad() {
        const m = this.mesh;
        if (!m) return { totalBytes: 0, loadedBytes: 0, ready: false };
        let totalBytes = 0, loadedBytes = 0, ready = true;
        for (let i = 0; i < m.nroots; i++) {
            const bytes = m.payloadSize[i] + m.texSize[i];
            totalBytes += bytes;
            if (this.status[i] === 2) loadedBytes += bytes;
            else if (this.status[i] !== 3) ready = false;
        }
        return { totalBytes, loadedBytes, ready };
    }

    // Requests candidates in error order. Room is made by evicting the resident node with the lowest
    // screen error — like the reference, ANY resident node qualifies, including nodes in the current cut
    // (the cut then retracts there and detail concentrates where the error is largest; with a tiny target
    // error and a model larger than the cache, restricting victims to nodes outside the cut would leave
    // nothing to evict and loading would stall). A victim is only taken when its error is clearly below
    // the candidate's (Nexus' 0.9 rule); otherwise requesting stops. This is what keeps a static view
    // from thrashing (evict -> re-request -> evict ...): parents outrank their children, so the ascending
    // order drains far/fine detail first and never uproots what the candidate refines.
    _schedule(res) {
        const o = this.options, m = this.mesh, t = this._traversal;
        this._abortUnneeded(res);
        if (this._pending >= o.maxPending || res.candidates.length === 0) return;
        const budget = this._rate > 0 ? this._rate * o.inflightTime * 1000 : Infinity;
        const nodeErr = (id) => res.visited[id] ? res.errors[id] : t.nodeError(m, id);
        let victims = null;   // resident nodes, lowest error first (built lazily)
        let evictedSelected = false;
        const rootsOnly = !this.initialLoad().ready;
        for (const c of res.candidates) {
            if (this._pending >= o.maxPending) break;
            if (this.status[c.id] !== 0 || (rootsOnly && c.id >= m.nroots)) continue;
            if (!rootsOnly && this._downloading > 0 && this._inflightBytes + m.payloadSize[c.id] + m.texSize[c.id] > budget) break;
            while (this.cacheBytes + m.nsize[c.id] > o.cacheSize) {
                if (!victims) {
                    victims = [];
                    for (const [id] of this.nodes) victims.push({ id, error: nodeErr(id) });
                    victims.sort((a, b) => a.error - b.error);
                }
                const worst = victims.length ? victims[0] : null;
                if (!worst || worst.error >= c.error * 0.9) {   // not worth it: stop requesting this frame
                    if (o.debug) this.debugInfo.lastStop = { candidate: c.id, candErr: c.error, victim: worst ? worst.id : -1, victimErr: worst ? worst.error : 0, time: Date.now() };
                    return this._afterEvict(res, evictedSelected);
                }
                victims.shift();
                if (res.selected[worst.id]) { res.selected[worst.id] = 0; evictedSelected = true; }
                if (o.debug) this._dbgEvent('evict', worst.id, worst.error);
                this._evict(worst.id);
            }
            if (o.debug) this._dbgEvent('load', c.id, c.error);
            this._request(c.id);
        }
        this._afterEvict(res, evictedSelected);
    }

    _trackView(modelView, projection) {
        const k = this._viewKey, a = modelView.elements, b = projection.elements;
        let changed = false;
        for (let i = 0; i < 16; i++) {
            if (k[i] !== a[i]) { changed = true; k[i] = a[i]; }
            if (k[16 + i] !== b[i]) { changed = true; k[16 + i] = b[i]; }
        }
        if (changed) this._viewChangedAt = performance.now();
    }

    _abortUnneeded(res) {
        if (performance.now() - this._viewChangedAt < this.options.abortDelay) return;
        for (const [id, req] of this._inflight) {
            if (!req.downloading || !req.ctrl || res.need[id]) continue;
            req.dead = true;
            req.ctrl.abort();
            this._downloaded(req, true);
            this._inflight.delete(id);
            this._pending--;
            this.status[id] = 0;
            if (this.options.debug) this._dbgEvent('abort', id, res.errors[id]);
        }
    }

    // A node evicted from the cut leaves a hole until the next traversal; re-apply the cut so its parent
    // covers the range this same frame.
    _afterEvict(res, evictedSelected) {
        if (evictedSelected) this._applyCut(res.selected);
    }

    // Each node has an opacity that moves toward 1 while selected and toward 0 when not, over fadeTime.
    // A node covers its area for its parent only once selected and fully opaque, so the parent keeps
    // drawing underneath while a child fades in (zoom in) or out (zoom out). A newly selected node whose
    // children are still drawn (zoom out) and the roots show at full opacity at once.
    _applyCut(selected) {
        const m = this.mesh, F = this.options.fadeTime, now = performance.now();
        const step = this._cutTime && F > 0 ? (now - this._cutTime) / F : 1;
        this._cutTime = now;
        if (!this._opaque || this._opaque.length !== m.nodesCount) this._opaque = new Uint8Array(m.nodesCount);
        const opaque = this._opaque;
        opaque.fill(0);
        let fading = false;
        for (const [id, n] of this.nodes) {
            if (selected[id]) n.alpha = n.alpha === 0 && (id < m.nroots || this._childDrawn(id)) ? 1 : Math.min(1, n.alpha + step);
            else n.alpha = Math.max(0, n.alpha - step);
            if (selected[id] && n.alpha >= 1) opaque[id] = 1;
            if (n.alpha > 0 && n.alpha < 1) fading = true;
        }
        this.fading = fading;
        for (const [id, n] of this.nodes) {
            if (n.alpha <= 0) { n.mesh.visible = false; continue; }
            const mat = n.material, fade = n.alpha < 1;
            const d = m.ndepth[id] + (fade ? 1 : 0);
            mat.transparent = fade;
            mat.opacity = n.alpha;
            mat.polygonOffset = d > 0;
            mat.polygonOffsetFactor = -d;
            mat.polygonOffsetUnits = -4 * d;
            const g = n.geometry;
            g.clearGroups();
            let offset = 0, end = 0, drawn = 0;
            const last = m.nfirstpatch[id + 1] - 1;
            for (let p = m.nfirstpatch[id]; p <= last; p++) {
                const child = m.patches[p * 3];
                if (!opaque[child]) {
                    end = m.patches[p * 3 + 1];
                    if (p < last) continue;
                }
                if (end > offset) { g.addGroup(offset * 3, (end - offset) * 3, 0); drawn += end - offset; }
                offset = m.patches[p * 3 + 1];
                end = offset;
            }
            n.mesh.visible = drawn > 0;
        }
    }

    _childDrawn(id) {
        const m = this.mesh;
        for (let p = m.nfirstpatch[id]; p < m.nfirstpatch[id + 1]; p++) {
            const c = m.patches[p * 3];
            if (c === m.sink) break;
            const n = this.nodes.get(c);
            if (n && n.alpha > 0) return true;
        }
        return false;
    }

    // ------------------------------------------------------------ public API

    get material() { return this._material; }
    set material(mat) {
        this._material = mat;
        for (const [, n] of this.nodes) {
            const old = n.material;
            n.material = this._nodeMaterial(mat, n.texture);
            n.mesh.material = [n.material];
            old.dispose();
        }
    }
    setRenderer(renderer) { this._renderer = renderer; }
    get cropVertices() { return this._crop; }
    set cropVertices(vertices) {
        const crop = vertices && vertices.length >= 3 ? vertices.map(p => ({ x: p.x, y: p.y })) : null;
        const changed = (crop ? crop.length : 0) !== (this._crop ? this._crop.length : 0);
        this._crop = crop;
        if (!changed) return;
        this._cropUniform.value = new Float32Array(crop ? (crop.length + 1) * 2 : 0);
        for (const [, n] of this.nodes) n.material.needsUpdate = true;
    }

    // ------------------------------------------------------------ debug introspection

    _dbgEvent(op, id, error) {
        const e = this.debugInfo.events;
        e.push({ op, id, error, time: Date.now() });
        if (e.length > 24) e.shift();
    }
    // Locks the camera the traversal/loading mechanism sees (pass null to resume following the render
    // camera). The mechanism keeps running against the locked view, so a free camera can inspect it.
    setDebugCamera(cam) { this._debugCamera = cam; }
    // One row per node of interest (resident, candidate or failed): position/radius of the tight sphere,
    // status (0 absent 1 loading 2 ready 3 failed), traversal error, frustum visibility, cut membership.
    debugRows() {
        if (!this.mesh || !this._traversal) return [];
        const m = this.mesh, t = this._traversal, cut = this.debugInfo.cut;
        const ids = new Set(this.nodes.keys());
        for (const c of this.debugInfo.candidates) ids.add(c.id);
        for (let i = 0; i < m.nodesCount; i++) if (this.status[i] === 1 || this.status[i] === 3) ids.add(i);
        const candErr = new Map(this.debugInfo.candidates.map((c, rank) => [c.id, rank]));
        const rows = [];
        for (const id of ids) {
            if (id === m.sink) continue;
            const o = id * 5, s = m.nspheres;
            const bo = id * 6, bx = m.nboxes;
            rows.push({
                id, x: s[o], y: s[o + 1], z: s[o + 2], r: s[o + 4],
                bmin: [bx[bo], bx[bo + 1], bx[bo + 2]],
                bmax: [bx[bo + 3], bx[bo + 4], bx[bo + 5]],
                status: this.status[id],
                err: t.nodeError(m, id),
                vis: t.nodeVisible(m, id),
                sel: cut ? !!cut.selected[id] : false,
                candRank: candErr.has(id) ? candErr.get(id) : -1,
            });
        }
        rows.sort((a, b) => b.err - a.err);
        return rows;
    }
    setTargetError(e) { this.options.targetError = e; this.currentError = Math.max(e, Math.min(this.options.maxError, this.currentError)); }
    get residentNodes() { return this.nodes.size; }
    get pendingRequests() { return this._pending; }
    raycast() { /* node meshes are regular children; Raycaster reaches them with recursive = true */ }
    copy() { throw new Error('NXTObject cannot be copied'); }
    toJSON() { return { metadata: { type: 'NXTObject' }, object: { url: this.url } }; }

    dispose() {
        this._disposed = true;
        if (this._headAbort) this._headAbort.abort();
        for (const [id, req] of this._inflight) { req.dead = true; if (req.ctrl) req.ctrl.abort(); this.status[id] = 3; }
        this._inflight.clear();
        for (const u of this._uploads) this._dropUpload(u);
        this._uploads = [];
        for (const id of Array.from(this.nodes.keys())) this._evict(id);
        if (this._material && !this.options.material) this._material.dispose();
        if (this._pool) {
            this._pool = null;
            if (--_sharedPoolUsers <= 0 && _sharedPool) { _sharedPool.dispose(); _sharedPool = null; _sharedPoolUsers = 0; }
        }
    }
}
