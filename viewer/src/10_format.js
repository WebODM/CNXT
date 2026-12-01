// ---------------------------------------------------------------- binary format

function parseAttribute(view, off) {
    const type = view.getUint8(off), number = view.getUint8(off + 1);
    return number ? { type, number, size: ATTR_SIZE[type] * number } : null;
}

// Parses header + metadata. Returns null if the buffer is too short for them.
function parseHeader(buffer) {
    if (buffer.byteLength < 88) return null;
    const view = new DataView(buffer);
    const magic = view.getUint32(0, true);
    if (magic !== MAGIC_NXT) throw new Error('not an NXT file (bad magic 0x' + magic.toString(16) + ')');
    const h = {
        version: view.getUint32(4, true),
        nvert: Number(view.getBigUint64(8, true)),
        nface: Number(view.getBigUint64(16, true)),
        vertex: {}, face: {},
        flags: view.getUint32(56, true),
        nodesCount: view.getUint32(60, true),
        patchesCount: view.getUint32(64, true),
        texturesCount: view.getUint32(68, true),
        sphere: [view.getFloat32(72, true), view.getFloat32(76, true), view.getFloat32(80, true), view.getFloat32(84, true)],
        metadata: null,
    };
    if (h.version < 2) throw new Error('unsupported NXT version ' + h.version + ' (rebuild the file with a current cnxt)');
    const vnames = ['position', 'normal', 'color', 'uv'];
    for (let i = 0; i < 4; i++) h.vertex[vnames[i]] = parseAttribute(view, 24 + i * 2);
    h.face.index = parseAttribute(view, 40);
    h.vsize = 0;
    for (const k of vnames) if (h.vertex[k]) h.vsize += h.vertex[k].size;
    h.fsize = h.face.index ? h.face.index.size : 0;
    h.compressed = !!(h.flags & (FLAG_MECO | FLAG_CORTO));
    if (h.flags & FLAG_MECO) throw new Error('MECO-compressed files are not supported');
    if (h.flags & FLAG_DEEPZOOM) throw new Error('deepzoom layouts are not supported');
    if (h.flags & ~(FLAG_MECO | FLAG_CORTO | FLAG_DEEPZOOM)) throw new Error('unsupported format flags 0x' + h.flags.toString(16));
    if (buffer.byteLength < 92) return null;
    const mlen = view.getUint32(88, true);
    const padded = (mlen + 3) & ~3;
    if (buffer.byteLength < 92 + padded) return null;
    if (mlen > 0) {
        const text = new TextDecoder('utf-8').decode(new Uint8Array(buffer, 92, mlen));
        try { h.metadata = JSON.parse(text); } catch (e) { throw new Error('invalid metadata JSON in header: ' + e.message); }
    }
    h.indexOffset = 92 + padded;
    h.indexSize = h.nodesCount * 44 + h.patchesCount * 12 + h.texturesCount * 68 + h.nodesCount * 24;
    h.indexEnd = h.indexOffset + h.indexSize;
    return h;
}

// Parses the node/patch/texture tables from `buffer` starting at byte `off`.
function parseIndex(h, buffer, off) {
    const view = new DataView(buffer);
    const n = h.nodesCount;
    const m = {
        noffset: new Float64Array(n),   // byte offsets (exceed 2^32)
        nvertices: new Uint32Array(n), nfaces: new Uint32Array(n),
        nerrors: new Float32Array(n), nspheres: new Float32Array(n * 5),
        nfirstpatch: new Uint32Array(n + 1),
        patches: new Uint32Array(h.patchesCount * 3),   // child, end triangle, texture
        textures: new Float64Array(h.texturesCount),
        sink: n - 1,
    };
    let p = off;
    for (let i = 0; i < n; i++, p += 44) {
        m.noffset[i] = view.getUint32(p, true) * PADDING;
        m.nvertices[i] = view.getUint16(p + 4, true);
        m.nfaces[i] = view.getUint16(p + 6, true);
        m.nerrors[i] = view.getFloat32(p + 8, true);
        for (let k = 0; k < 4; k++) m.nspheres[i * 5 + k] = view.getFloat32(p + 20 + k * 4, true);
        m.nspheres[i * 5 + 4] = view.getFloat32(p + 36, true);
        m.nfirstpatch[i] = view.getUint32(p + 40, true);
    }
    m.nfirstpatch[n] = h.patchesCount;
    for (let i = 0; i < h.patchesCount * 3; i++, p += 4) m.patches[i] = view.getUint32(p, true);
    for (let i = 0; i < h.texturesCount; i++, p += 68) m.textures[i] = view.getUint32(p, true) * PADDING;
    // per-node model-space AABBs (min xyz, max xyz), the Cesium-style bounding volumes
    m.nboxes = new Float32Array(n * 6);
    for (let i = 0; i < n * 6; i++, p += 4) m.nboxes[i] = view.getFloat32(p, true);
    // roots: nodes never referenced as a child
    m.nroots = n;
    for (let j = 0; j < n && j < m.nroots; j++)
        for (let i = m.nfirstpatch[j]; i < m.nfirstpatch[j + 1]; i++)
            if (m.patches[i * 3] < m.nroots) m.nroots = m.patches[i * 3];
    if (m.nroots < 1 || m.nroots >= n) m.nroots = Math.max(1, Math.min(n - 1, m.nroots));
    // depth: longest path from a root (ids are topologically ordered: children follow their parents)
    m.ndepth = new Uint8Array(n);
    for (let j = 0; j < n; j++)
        for (let i = m.nfirstpatch[j]; i < m.nfirstpatch[j + 1]; i++) {
            const c = m.patches[i * 3];
            if (c !== n - 1 && c > j && m.ndepth[c] < m.ndepth[j] + 1) m.ndepth[c] = m.ndepth[j] + 1;
        }
    // per-node byte ranges: [payload | texture], contiguous when the texture follows the payload
    m.ntex = new Int32Array(n).fill(-1);
    m.payloadSize = new Float64Array(n);
    m.texSize = new Float64Array(n);
    m.rangeEnd = new Float64Array(n);
    for (let i = 0; i < n - 1; i++) {
        const start = m.noffset[i], next = m.noffset[i + 1];
        let end = next;
        const fp = m.nfirstpatch[i];
        const t = fp < h.patchesCount ? m.patches[fp * 3 + 2] : NO_TEX;
        if (t !== NO_TEX && t + 1 < h.texturesCount) {
            m.ntex[i] = t;
            const toff = m.textures[t], tend = m.textures[t + 1];
            m.texSize[i] = tend - toff;
            if (toff > start && toff < next) { end = toff; m.rangeEnd[i] = tend; }
            else m.rangeEnd[i] = next;
        } else m.rangeEnd[i] = next;
        m.payloadSize[i] = end - start;
    }
    // resident-size estimate (GPU bytes): geometry + decoded JPEG texture (RGBA8 + mips, ~10x the blob)
    m.nsize = new Float64Array(n);
    for (let i = 0; i < n - 1; i++) m.nsize[i] = m.nvertices[i] * h.vsize + m.nfaces[i] * 6 + m.texSize[i] * 10;
    return m;
}
