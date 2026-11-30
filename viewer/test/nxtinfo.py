#!/usr/bin/env python3
"""Parses an NXT (or legacy Nexus NXS) file and checks its structural invariants."""
import struct, sys, json, math

PAD = 256

def read_header(f):
    h = f.read(88)
    if len(h) < 88: raise SystemExit("file too small")
    magic, version, nvert, nface = struct.unpack_from("<IIQQ", h, 0)
    vattr = struct.unpack_from("<16B", h, 24)
    fattr = struct.unpack_from("<16B", h, 40)
    flags, nnodes, npatches, ntex = struct.unpack_from("<IIII", h, 56)
    sphere = struct.unpack_from("<4f", h, 72)
    return dict(magic=magic, version=version, nvert=nvert, nface=nface, vattr=vattr, fattr=fattr,
                flags=flags, nnodes=nnodes, npatches=npatches, ntex=ntex, sphere=sphere)

def main(path):
    f = open(path, "rb")
    h = read_header(f)
    is_nxt = h["magic"] == 0x4E787420
    is_nxs = h["magic"] == 0x4E787320
    if not (is_nxt or is_nxs): raise SystemExit("bad magic 0x%08x" % h["magic"])
    print("format: %s version %d" % ("NXT" if is_nxt else "NXS(legacy)", h["version"]))
    meta = None
    if is_nxt:
        (mlen,) = struct.unpack("<I", f.read(4))
        mraw = f.read(mlen)
        f.read((-mlen) % 4)
        if mlen:
            meta = json.loads(mraw.decode("utf-8"))
            print("metadata:", json.dumps(meta)[:200])
        else:
            print("metadata: (none)")
    names = ["NONE","BYTE","UBYTE","SHORT","USHORT","INT","UINT","FLOAT","DOUBLE"]
    sizes = [0,1,1,2,2,4,4,4,8]
    vsize = 0
    comps = ["coord","normal","color","tex"]
    for i in range(4):
        t, n = h["vattr"][2*i], h["vattr"][2*i+1]
        if n: print("  vertex.%s: %s x %d" % (comps[i], names[t], n)); vsize += sizes[t]*n
    ft, fn = h["fattr"][0], h["fattr"][1]
    fsize = sizes[ft]*fn
    print("  face.index: %s x %d" % (names[ft], fn))
    fl = h["flags"]
    print("flags: 0x%x %s" % (fl, " ".join(n for b,n in [(1,"PTEXTURE"),(2,"MECO"),(4,"CORTO"),(8,"DEEPZOOM")] if fl & b)))
    print("nvert=%d nface=%d nodes=%d patches=%d textures=%d sphere=%s" % (h["nvert"], h["nface"], h["nnodes"], h["npatches"], h["ntex"], [round(x,3) for x in h["sphere"]]))
    nodes = [struct.unpack("<IHHf4h4ffI", f.read(44)) for _ in range(h["nnodes"])]
    patches = [struct.unpack("<III", f.read(12)) for _ in range(h["npatches"])]
    textures = [struct.unpack("<I16f", f.read(68))[0] for _ in range(h["ntex"])]
    boxes = None
    if is_nxt and h["version"] >= 2:
        boxes = [struct.unpack("<6f", f.read(24)) for _ in range(h["nnodes"])]
    f.seek(0, 2); fsz = f.tell()
    n = h["nnodes"]
    sink = n - 1
    errors = 0
    def err(m):
        nonlocal errors
        errors += 1
        if errors <= 20: print("  ERROR:", m)
    # sink
    if nodes[sink][1] != 0 or nodes[sink][2] != 0: err("sink has geometry")
    if nodes[sink][13] != h["npatches"]: err("sink first_patch != npatches")
    if nodes[sink][0]*PAD > fsz: err("sink offset beyond EOF")
    # roots
    nroots = n
    for i in range(n - 1):
        for p in range(nodes[i][13], nodes[i+1][13]):
            child = patches[p][0]
            if child != sink and child < nroots: nroots = child
    if nroots >= n: nroots = n - 1   # no node referenced as child (single-level file): all real nodes are roots
    print("roots: %d" % nroots)
    # v2 bounding boxes: finite, min <= max, non-degenerate for real nodes, parents contain children
    if boxes is not None:
        for i in range(n - 1):
            b6 = boxes[i]
            if not all(math.isfinite(x) for x in b6): err("node %d box not finite" % i)
            if any(b6[k] > b6[k+3] for k in range(3)): err("node %d box min > max" % i)
            if b6[0] == b6[3] and b6[1] == b6[4] and b6[2] == b6[5]: err("node %d box degenerate" % i)
            for p in range(nodes[i][13], nodes[i+1][13]):
                child = patches[p][0]
                if child == sink: break
                cb = boxes[child]
                if any(cb[k] < b6[k] - 1e-3 for k in range(3)) or any(cb[k+3] > b6[k+3] + 1e-3 for k in range(3)):
                    err("node %d box does not contain child %d box" % (i, child))
        print("boxes: %d (saturated AABBs verified)" % (n - 1))
    levels = {}
    compressed = bool(fl & 4)
    total_payload = 0; total_tex = 0
    leaf_errors = []
    for i in range(n - 1):
        off, nv, nf, error, c0,c1,c2,c3, sx,sy,sz,sr, tight, fp = nodes[i]
        nxt_off = nodes[i+1][0]
        if nodes[i+1][13] <= fp and i + 1 < n: err("node %d has no patches" % i)
        if nv == 0 or nf == 0: err("node %d empty" % i)
        if not (error > 0): err("node %d error %g" % (i, error))
        if tight > sr * 1.0001: err("node %d tight radius > sphere radius" % i)
        prev = 0
        texid = None
        for p in range(fp, nodes[i+1][13]):
            child, end, tex = patches[p]
            if end <= prev or end > nf: err("node %d patch %d bad triangle range %d..%d (nf=%d)" % (i, p, prev, end, nf))
            prev = end
            if texid is None: texid = tex
            elif tex != texid: err("node %d patches reference different textures" % i)
            if child != sink:
                if child <= i: err("node %d child %d is not > parent" % (i, child))
                c = nodes[child]
                if c[3] >= error: err("node %d error %g <= child %d error %g" % (i, error, child, c[3]))
                d = math.dist((sx,sy,sz), (c[8],c[9],c[10]))
                if d + c[11] > sr * 1.001: err("node %d sphere does not contain child %d sphere" % (i, child))
            else:
                leaf_errors.append(error)
        if prev != nf: err("node %d patches end at %d != nface %d" % (i, prev, nf))
        # sizes
        start = off * PAD
        end_all = nxt_off * PAD
        if texid is not None and texid != 0xffffffff:
            if texid >= len(textures) - 1: err("node %d texture index %d out of range" % (i, texid))
            else:
                toff = textures[texid] * PAD
                tend = textures[texid+1] * PAD
                if not (start < toff < end_all): err("node %d texture %d not interleaved (start %d tex %d end %d)" % (i, texid, start, toff, end_all))
                total_tex += tend - toff
                payload_end = toff
        else:
            payload_end = end_all
        psize = payload_end - start
        raw = nv * vsize + nf * fsize
        if not compressed and psize < raw: err("node %d payload %d < raw size %d" % (i, psize, raw))
        total_payload += psize
        # depth
    print("payload bytes: %d, texture bytes: %d, file: %d" % (total_payload, total_tex, fsz))
    if leaf_errors: print("leaf error min/max: %g / %g" % (min(leaf_errors), max(leaf_errors)))
    print("node count by nface bucket:", sorted({(nf//8192)*8192: 0 for nf in [nd[2] for nd in nodes[:-1]]}.keys()))
    print("%s (%d errors)" % ("OK" if errors == 0 else "FAILED", errors))
    return 0 if errors == 0 else 1

if __name__ == "__main__":
    sys.exit(main(sys.argv[1]))
