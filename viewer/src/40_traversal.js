// ---------------------------------------------------------------- priority queue + traversal

class PriorityQueue {
    constructor(max) { this.error = new Float32Array(max); this.data = new Int32Array(max); this.size = 0; }
    push(id, error) {
        let i = this.size++;
        this.error[i] = error; this.data[i] = id;
        while (i > 0) {
            const p = (i - 1) >> 1;
            if (this.error[p] >= this.error[i]) break;
            this._swap(i, p); i = p;
        }
    }
    pop() {
        const top = this.data[0];
        this.size--;
        if (this.size > 0) {
            this.error[0] = this.error[this.size]; this.data[0] = this.data[this.size];
            let i = 0;
            for (;;) {
                const l = 2 * i + 1, r = l + 1;
                let m = i;
                if (l < this.size && this.error[l] > this.error[m]) m = l;
                if (r < this.size && this.error[r] > this.error[m]) m = r;
                if (m === i) break;
                this._swap(i, m); i = m;
            }
        }
        return top;
    }
    _swap(a, b) {
        const e = this.error[a]; this.error[a] = this.error[b]; this.error[b] = e;
        const d = this.data[a]; this.data[a] = this.data[b]; this.data[b] = d;
    }
}

const _tmpMat = new THREE.Matrix4(), _mvp = new THREE.Matrix4(), _mvpInv = new THREE.Matrix4(), _mvInv = new THREE.Matrix4();
function invertMatrix(dst, src) { dst.copy(src); if (dst.invert) dst.invert(); else dst.getInverse(src); return dst; }

class Traversal {
    constructor() {
        this.maxBlocked = 30;
        this.lastTargetError = 0;   // target of the last traverse(); used to cap off-frustum node errors
        this.planes = new Float32Array(24);
        this.viewpoint = new Float32Array(3);
        this.currentResolution = 1;
        this.drawBudget = 5 * (1 << 20);
    }
    // modelView / projection: THREE.Matrix4; viewportWidth in device pixels
    updateView(projection, modelView, viewportWidth) {
        const mvp = _mvp.multiplyMatrices(projection, modelView).elements;
        const mvpInv = invertMatrix(_mvpInv, _mvp).elements;
        const e = invertMatrix(_mvInv, modelView).elements;
        this.viewpoint[0] = e[12]; this.viewpoint[1] = e[13]; this.viewpoint[2] = e[14];
        const m = mvp, p = this.planes;
        p[0] = m[3] + m[0]; p[1] = m[7] + m[4]; p[2] = m[11] + m[8]; p[3] = m[15] + m[12];     // left
        p[4] = m[3] - m[0]; p[5] = m[7] - m[4]; p[6] = m[11] - m[8]; p[7] = m[15] - m[12];     // right
        p[8] = m[3] + m[1]; p[9] = m[7] + m[5]; p[10] = m[11] + m[9]; p[11] = m[15] + m[13];   // bottom
        p[12] = m[3] - m[1]; p[13] = m[7] - m[5]; p[14] = m[11] - m[9]; p[15] = m[15] - m[13]; // top
        p[16] = m[3] + m[2]; p[17] = m[7] + m[6]; p[18] = m[11] + m[10]; p[19] = m[15] + m[14]; // near
        p[20] = m[3] - m[2]; p[21] = m[7] - m[6]; p[22] = m[11] - m[10]; p[23] = m[15] - m[14]; // far
        for (let i = 0; i < 24; i += 4) {
            const l = Math.sqrt(p[i] * p[i] + p[i + 1] * p[i + 1] + p[i + 2] * p[i + 2]) || 1;
            p[i] /= l; p[i + 1] /= l; p[i + 2] /= l; p[i + 3] /= l;
        }
        // Nexus resolution metric: world width of the view at distance 1 (x2), divided by the viewport width
        const mi = mvpInv;
        const r3 = mi[3] + mi[15], l3 = -mi[3] + mi[15];
        const r0 = (mi[0] + mi[12]) / r3, r1 = (mi[1] + mi[13]) / r3, r2 = (mi[2] + mi[14]) / r3;
        const l0 = (-mi[0] + mi[12]) / l3 - r0, l1 = (-mi[1] + mi[13]) / l3 - r1, l2 = (-mi[2] + mi[14]) / l3 - r2;
        const side = Math.sqrt(l0 * l0 + l1 * l1 + l2 * l2);
        const c0 = mi[12] / mi[15] - this.viewpoint[0], c1 = mi[13] / mi[15] - this.viewpoint[1], c2 = mi[14] / mi[15] - this.viewpoint[2];
        const dist = Math.sqrt(c0 * c0 + c1 * c1 + c2 * c2) || 1e-6;
        this.currentResolution = (2 * side / dist) / Math.max(1, viewportWidth);
        if (!isFinite(this.currentResolution) || this.currentResolution <= 0) this.currentResolution = 1e-6;
    }
    // Signed frustum clearance of node id's AABB: for each plane, evaluate the box corner farthest
    // along the plane normal (the "positive vertex" test); negative means the box is fully outside
    // that plane, i.e. the node is not visible.
    boxClearance(mesh, id) {
        const bx = mesh.nboxes;
        const o = id * 6, p = this.planes;
        let min = 1e20;
        for (let i = 0; i < 24; i += 4) {
            const px = p[i] > 0 ? bx[o + 3] : bx[o], py = p[i + 1] > 0 ? bx[o + 4] : bx[o + 1], pz = p[i + 2] > 0 ? bx[o + 5] : bx[o + 2];
            const d = p[i] * px + p[i + 1] * py + p[i + 2] * pz + p[i + 3];
            if (d < min) min = d;
        }
        return min;
    }
    nodeVisible(mesh, id) { return this.boxClearance(mesh, id) >= 0; }
    // Euclidean distance from the viewpoint to node id's AABB (0 inside), Cesium's distanceToTile.
    boxDistance(mesh, id) {
        const bx = mesh.nboxes;
        const b = this.viewpoint;
        const o = id * 6;
        const dx = Math.max(bx[o] - b[0], 0, b[0] - bx[o + 3]);
        const dy = Math.max(bx[o + 1] - b[1], 0, b[1] - bx[o + 4]);
        const dz = Math.max(bx[o + 2] - b[2], 0, b[2] - bx[o + 5]);
        return Math.sqrt(dx * dx + dy * dy + dz * dz);
    }
    nodeError(mesh, n) {
        // distance to the node's bounding box
        let dist = this.boxDistance(mesh, n);
        if (dist < 0.1) dist = 0.1;
        let error = mesh.nerrors[n] / (this.currentResolution * dist);   // in pixels (half projected size)
        const d = this.boxClearance(mesh, n);
        if (d < 0) error /= 101.0;   // the volume is fully outside the frustum
        if (d < 0) {
            // d < 0 means no part of the tight sphere is inside the frustum. The reference's penalties
            // (flat /101, graded up to /101) are not enough at close range: with the camera inside a
            // coarse node's sphere the raw error is ~1e6 px, and 1e4 px still outranks everything, so
            // invisible nodes were refined, drawn and kept hot in the cache. Capping below the current
            // target guarantees they are blocked from the cut and become the first eviction victims,
            // while the penalized value keeps their relative order (so they are refetched near-first
            // when the camera turns back).
            const cap = this.lastTargetError * 0.9;
            if (cap > 0 && error > cap) error = cap;
        }
        return error;
    }
    // Computes the cut. status[id]: 0 = absent, 1 = loading, 2 = ready, 3 = failed.
    // Every level holds the same, identically quantized triangles (only the texture changes), so the
    // wanted cut is computed ignoring residency and every resident wanted node is drawn, finer levels in
    // front (see _applyCut): a node never waits for its ancestors. need[id] marks the nodes worth having:
    // roots and the wanted nodes the view ends up showing somewhere: those with a patch whose child is
    // not wanted (a node's children each cover part of it, so one wanted child does not cover the rest).
    // Candidates are the absent ones,
    // closest to the viewpoint first, so the detail the view ends up with streams in directly instead of
    // every coarser level first.
    traverse(mesh, status, currentError) {
        this.lastTargetError = currentError;
        const n = mesh.nodesCount;
        const visited = new Uint8Array(n), blocked = new Uint8Array(n), selected = new Uint8Array(n), wanted = new Uint8Array(n), need = new Uint8Array(n);
        const errors = new Float32Array(n);
        const queue = new PriorityQueue(n);
        const candidates = [];
        const insert = (id) => { visited[id] = 1; errors[id] = this.nodeError(mesh, id); queue.push(id, errors[id]); };
        for (let i = 0; i < mesh.nroots; i++) insert(i);
        let drawSize = 0, nblocked = 0;
        while (queue.size && nblocked < this.maxBlocked) {
            const error = queue.error[0];
            const id = queue.pop();
            const block = blocked[id] === 1 || (id >= mesh.nroots && error < currentError) || drawSize > this.drawBudget;
            if (block) nblocked++;
            else {
                wanted[id] = 1;
                if (this.nodeVisible(mesh, id)) drawSize += mesh.nvertices[id] * 0.8;
                if (status[id] === 2) selected[id] = 1;
            }
            for (let p = mesh.nfirstpatch[id]; p < mesh.nfirstpatch[id + 1]; p++) {
                const child = mesh.patches[p * 3];
                if (child === mesh.sink) break;
                if (block) blocked[child] = 1;
                if (!visited[child]) insert(child);
            }
        }
        for (let id = 0; id < n; id++) {
            if (!wanted[id]) continue;
            // A wanted node is shown where one of its patches has no wanted child (or is a leaf patch).
            // dist is how close the nearest shown part is: a patch's triangles are its child's triangles
            // (every level holds the same ones), so they lie in the child's box (the node's own box for a
            // leaf patch). A coarse node's own box spans most of the model and would rank it first even
            // when what it shows is far away. Infinity = not shown anywhere (not needed, except roots).
            let dist = Infinity;
            for (let p = mesh.nfirstpatch[id]; p < mesh.nfirstpatch[id + 1]; p++) {
                const child = mesh.patches[p * 3];
                if (child === mesh.sink) { dist = Math.min(dist, this.boxDistance(mesh, id)); break; }
                if (!wanted[child]) dist = Math.min(dist, this.boxDistance(mesh, child));
            }
            if (dist === Infinity) {
                if (id >= mesh.nroots) continue;
                dist = this.boxDistance(mesh, id);
            }
            need[id] = 1;
            if (status[id] === 0) candidates.push({ id, error: errors[id], dist: Math.max(0, dist) });
        }
        candidates.sort((a, b) => (a.dist - b.dist) || (b.error - a.error));
        return { selected, visited, errors, need, candidates };
    }
}
