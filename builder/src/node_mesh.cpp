#include "node_mesh.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <unordered_map>

namespace cnxt {
namespace {

struct WeldKey {
    float p[3], uv[2];
    uint32_t tex;
    bool operator==(const WeldKey& o) const { return memcmp(this, &o, sizeof(WeldKey)) == 0; }
};
struct WeldHash {
    size_t operator()(const WeldKey& k) const {
        const uint32_t* w = (const uint32_t*)&k;
        uint64_t h = 1469598103934665603ULL;
        for (size_t i = 0; i < sizeof(WeldKey) / 4; i++) { h ^= w[i]; h *= 1099511628211ULL; }
        return (size_t)(h ^ (h >> 29));
    }
};
static_assert(sizeof(WeldKey) == 24, "WeldKey must be packed");

inline WeldKey keyOf(const Vtx& v, uint32_t tex) {
    WeldKey k;
    k.p[0] = v.p.x; k.p[1] = v.p.y; k.p[2] = v.p.z;
    k.uv[0] = v.uv.x; k.uv[1] = v.uv.y;
    k.tex = tex;
    // normalize -0.0 so it welds with 0.0
    for (float* f : {&k.p[0], &k.p[1], &k.p[2], &k.uv[0], &k.uv[1]}) if (*f == 0.0f) *f = 0.0f;
    return k;
}

} // namespace

uint32_t assignWeldIds(std::vector<Tri>& tris) {
    const size_t n = tris.size() * 3;
    size_t cap = 16;
    while (cap < n * 2) cap <<= 1;
    std::vector<uint32_t> slot(cap, 0xffffffffu);   // corner index (tri*3+k) of the first corner with this key
    std::vector<WeldKey> keys(n);
    WeldHash hash;
    uint32_t count = 0;
    for (size_t t = 0; t < tris.size(); t++) {
        for (int k = 0; k < 3; k++) {
            const size_t ci = t * 3 + k;
            keys[ci] = keyOf(tris[t].v[k], tris[t].tex);
            size_t h = hash(keys[ci]) & (cap - 1);
            for (;;) {
                uint32_t s = slot[h];
                if (s == 0xffffffffu) { slot[h] = (uint32_t)ci; tris[t].id[k] = count++; break; }
                if (keys[s] == keys[ci]) { tris[t].id[k] = tris[s / 3].id[s % 3]; break; }
                h = (h + 1) & (cap - 1);
            }
        }
    }
    return count;
}

namespace {

// Per-thread map from global weld id to a local index, reset in O(1) with a generation stamp.
struct IdMap {
    std::vector<uint32_t> gen, local;
    uint32_t cur = 0;
    void begin() {
        if (++cur == 0) { std::fill(gen.begin(), gen.end(), 0); cur = 1; }
    }
    // Returns the local index of `id`, or inserts `next` and returns 0xffffffff.
    inline uint32_t find(uint32_t id, uint32_t next) {
        if (id >= gen.size()) { gen.resize((size_t)id * 2 + 1024, 0); local.resize(gen.size()); }
        if (gen[id] == cur) return local[id];
        gen[id] = cur;
        local[id] = next;
        return 0xffffffffu;
    }
};
thread_local IdMap tIdMap;

} // namespace

size_t weldedVertexCount(const std::vector<Tri>& tris, const std::vector<uint32_t>& cell) {
    IdMap& m = tIdMap;
    m.begin();
    uint32_t count = 0;
    for (uint32_t ti : cell) {
        const Tri& t = tris[ti];
        for (int k = 0; k < 3; k++) if (m.find(t.id[k], count) == 0xffffffffu) count++;
    }
    return count;
}

void buildNodeMesh(const std::vector<Tri>& tris, const std::vector<uint32_t>& cellIn, const uint32_t* parentTag, NodeMesh& out) {
    out = NodeMesh();
    std::vector<uint32_t> cell(cellIn);
    // faces sorted by source node -> patches (level 0 has only NO_NODE)
    if (parentTag) std::stable_sort(cell.begin(), cell.end(), [&](uint32_t a, uint32_t b) { return parentTag[a] < parentTag[b]; });
    IdMap& map = tIdMap;
    map.begin();
    out.idx.reserve(cell.size() * 3);
    out.ftex.reserve(cell.size());
    out.fnode.reserve(cell.size());
    out.verts.reserve(cell.size());
    out.vtex.reserve(cell.size());
    for (uint32_t ti : cell) {
        const Tri& t = tris[ti];
        uint32_t vi[3];
        for (int k = 0; k < 3; k++) {
            const uint32_t next = (uint32_t)out.verts.size();
            uint32_t l = map.find(t.id[k], next);
            if (l == 0xffffffffu) {
                l = next;
                out.verts.push_back(t.v[k]);
                out.vtex.push_back(t.tex);
            }
            vi[k] = l;
        }
        if (vi[0] == vi[1] || vi[1] == vi[2] || vi[0] == vi[2]) continue;
        out.idx.push_back(vi[0]); out.idx.push_back(vi[1]); out.idx.push_back(vi[2]);
        out.ftex.push_back(t.tex);
        out.fnode.push_back(parentTag ? parentTag[ti] : NO_NODE);
    }
    // patches: one per run of equal source node; triangle_offset = END index
    size_t nf = out.faceCount();
    for (size_t i = 0; i < nf; i++) {
        if (i + 1 == nf || out.fnode[i + 1] != out.fnode[i]) {
            nxt::Patch p;
            p.node = out.fnode[i];
            p.triangle_offset = (uint32_t)(i + 1);
            p.texture = NO_TEX;
            out.patches.push_back(p);
        }
    }
}

Sphere boundingSphere(const std::vector<Vtx>& verts) {
    Sphere s;
    if (verts.empty()) return s;
    // Ritter: farthest from an arbitrary point, then farthest from that, then grow.
    const Vec3 p0 = verts[0].p;
    Vec3 a = p0; float da = -1;
    for (auto& v : verts) { float d = dot(v.p - p0, v.p - p0); if (d > da) { da = d; a = v.p; } }
    Vec3 b = a; float db = -1;
    for (auto& v : verts) { float d = dot(v.p - a, v.p - a); if (d > db) { db = d; b = v.p; } }
    s.c = (a + b) * 0.5f;
    s.r = std::sqrt(db) * 0.5f;
    for (int pass = 0; pass < 2; pass++) {
        for (auto& v : verts) {
            Vec3 d = v.p - s.c;
            float dist = length(d);
            if (dist > s.r) {
                float nr = (s.r + dist) * 0.5f;
                float k = (nr - s.r) / dist;
                s.c = s.c + d * k;
                s.r = nr;
            }
        }
    }
    // final safety: make sure every point is inside (float rounding)
    float maxd = 0;
    for (auto& v : verts) maxd = std::max(maxd, length(v.p - s.c));
    s.r = std::max(s.r, maxd) * 1.0001f;
    return s;
}

void normalCone(const NodeMesh& m, int16_t out[4]) {
    Vec3 axis(0, 0, 0);
    std::vector<Vec3> fn;
    fn.reserve(m.faceCount());
    for (size_t f = 0; f < m.faceCount(); f++) {
        const Vec3& a = m.verts[m.idx[f * 3]].p;
        const Vec3& b = m.verts[m.idx[f * 3 + 1]].p;
        const Vec3& c = m.verts[m.idx[f * 3 + 2]].p;
        Vec3 n = cross(b - a, c - a);
        float l = length(n);
        if (l <= 0 || !std::isfinite(l)) continue;
        axis += n;   // area weighted
        fn.push_back(n * (1.0f / l));
    }
    if (length(axis) <= 0) { out[0] = out[1] = out[2] = 0; out[3] = 32766; return; }
    axis = normalize(axis);
    float minCos = 1.0f;
    for (auto& n : fn) minCos = std::min(minCos, dot(n, axis));
    float sinHalf = std::sqrt(std::max(0.0f, 1.0f - minCos * minCos));
    if (minCos < 0) sinHalf = 1.0f;
    out[0] = (int16_t)(axis.x * 32766); out[1] = (int16_t)(axis.y * 32766); out[2] = (int16_t)(axis.z * 32766);
    out[3] = (int16_t)(sinHalf * 32766);
}

float averageEdgeLength(const NodeMesh& m) {
    double sum = 0;
    size_t n = 0;
    for (size_t f = 0; f < m.faceCount(); f++) {
        for (int k = 0; k < 3; k++) {
            const Vec3& a = m.verts[m.idx[f * 3 + k]].p;
            const Vec3& b = m.verts[m.idx[f * 3 + (k + 1) % 3]].p;
            sum += length(a - b);
            n++;
        }
    }
    return n ? (float)(sum / n) : 0.f;
}

void serializeNode(const NodeMesh& m, const nxt::Signature& sig, std::vector<uint8_t>& out) {
    size_t nv = m.verts.size(), nf = m.faceCount();
    out.resize(nv * sig.vertex.size() + nf * sig.face.size());
    uint8_t* p = out.data();
    for (size_t i = 0; i < nv; i++) { memcpy(p, &m.verts[i].p, 12); p += 12; }
    if (sig.hasTextures()) for (size_t i = 0; i < nv; i++) { memcpy(p, &m.verts[i].uv, 8); p += 8; }
    if (sig.hasNormals()) {
        for (size_t i = 0; i < nv; i++) {
            Vec3 n = normalize(m.verts[i].n);
            int16_t q[3] = {(int16_t)std::lround(n.x * 32766), (int16_t)std::lround(n.y * 32766), (int16_t)std::lround(n.z * 32766)};
            memcpy(p, q, 6); p += 6;
        }
    }
    if (sig.hasColors()) for (size_t i = 0; i < nv; i++) { memcpy(p, m.verts[i].c, 4); p += 4; }
    if (sig.hasIndex()) {
        for (size_t i = 0; i < nf * 3; i++) { uint16_t v = (uint16_t)m.idx[i]; memcpy(p, &v, 2); p += 2; }
    }
}

} // namespace cnxt
