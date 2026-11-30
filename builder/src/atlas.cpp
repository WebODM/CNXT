#include "atlas.h"
#include "perf.h"
#include "stb_rect_pack.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <unordered_map>

namespace cnxt {
namespace {

using Cluster = AtlasRegion;

struct FaceInfo {
    double cx, cy;              // centroid, level-L pixels
    double x0, y0, x1, y1;      // bbox
    double area;
};

// Recursive quadtree over texture space: a cell is split while the bbox of its faces is much larger
// than the faces themselves (sparse usage), down to `minCell` pixels. Leaves become clusters.
void subdivide(const std::vector<FaceInfo>& info, std::vector<uint32_t>& faces, double x0, double y0, double size,
               double minCell, double maxCell, uint32_t tex, std::vector<Cluster>& clusters, std::vector<uint32_t>& fcluster, int depth) {
    if (faces.empty()) return;
    Cluster c;
    c.tex = tex;
    double faceArea = 0;
    for (uint32_t f : faces) {
        const FaceInfo& fi = info[f];
        c.x0 = std::min(c.x0, fi.x0); c.x1 = std::max(c.x1, fi.x1); c.y0 = std::min(c.y0, fi.y0); c.y1 = std::max(c.y1, fi.y1);
        faceArea += fi.area;
    }
    double rectArea = (c.x1 - c.x0) * (c.y1 - c.y0);
    bool sparse = rectArea > 1.5 * faceArea + 64.0;
    bool tooBig = (c.x1 - c.x0) > maxCell || (c.y1 - c.y0) > maxCell;
    if ((sparse || tooBig) && size > minCell && faces.size() > 1 && depth < 24) {
        double h = size * 0.5;
        std::vector<uint32_t> q[4];
        for (uint32_t f : faces) {
            const FaceInfo& fi = info[f];
            int ix = fi.cx >= x0 + h ? 1 : 0, iy = fi.cy >= y0 + h ? 1 : 0;
            q[iy * 2 + ix].push_back(f);
        }
        bool allInOne = false;
        for (int i = 0; i < 4; i++) if (q[i].size() == faces.size()) allInOne = true;
        if (!allInOne) {
            faces.clear(); faces.shrink_to_fit();
            for (int i = 0; i < 4; i++) subdivide(info, q[i], x0 + (i & 1) * h, y0 + (i >> 1) * h, h, minCell, maxCell, tex, clusters, fcluster, depth + 1);
            return;
        }
        // all faces in one quadrant: descend into it without wasting a level
        for (int i = 0; i < 4; i++) if (!q[i].empty()) { subdivide(info, q[i], x0 + (i & 1) * h, y0 + (i >> 1) * h, h, minCell, maxCell, tex, clusters, fcluster, depth + 1); return; }
    }
    uint32_t cid = (uint32_t)clusters.size();
    for (uint32_t f : faces) fcluster[f] = cid;
    clusters.push_back(c);
}

// Clusters faces in texture space; splits shared vertices across clusters. Returns false if the
// resulting vertex count would exceed the uint16 limit (caller retries with a larger minimum cell).
bool clusterFaces(const NodeMesh& in, const Textures& pyr, int level, double minCell, double maxCell, NodeMesh& out,
                  std::vector<Cluster>& clusters, std::vector<uint32_t>& vcluster) {
    const size_t nf = in.faceCount();
    std::vector<FaceInfo> info(nf);
    std::unordered_map<uint32_t, std::vector<uint32_t>> byTex;
    for (size_t f = 0; f < nf; f++) {
        uint32_t tex = in.ftex[f];
        if (tex == NO_TEX) continue;
        const double w = pyr.width(tex, level), h = pyr.height(tex, level);
        FaceInfo& fi = info[f];
        fi.x0 = fi.y0 = 1e30; fi.x1 = fi.y1 = -1e30; fi.cx = fi.cy = 0;
        double px[3], py[3];
        for (int k = 0; k < 3; k++) {
            const Vec2& uv = in.verts[in.idx[f * 3 + k]].uv;
            px[k] = uv.x * w; py[k] = uv.y * h;
            fi.x0 = std::min(fi.x0, px[k]); fi.x1 = std::max(fi.x1, px[k]); fi.y0 = std::min(fi.y0, py[k]); fi.y1 = std::max(fi.y1, py[k]);
            fi.cx += px[k] / 3; fi.cy += py[k] / 3;
        }
        fi.area = std::fabs((px[1] - px[0]) * (py[2] - py[0]) - (py[1] - py[0]) * (px[2] - px[0])) * 0.5;
        byTex[tex].push_back((uint32_t)f);
    }
    clusters.clear();
    std::vector<uint32_t> fcluster(nf, 0xffffffffu);
    for (auto& kv : byTex) {
        uint32_t tex = kv.first;
        double size = std::max(pyr.width(tex, level), pyr.height(tex, level));
        subdivide(info, kv.second, 0, 0, size, minCell, maxCell, tex, clusters, fcluster, 0);
    }
    // vertex split by (vertex, cluster): per vertex a short chain of (cluster, new index)
    struct Entry { uint32_t cid, idx, next; };
    std::vector<uint32_t> head(in.verts.size(), 0xffffffffu);
    std::vector<Entry> entries;
    entries.reserve(in.verts.size() + in.verts.size() / 4);
    out = NodeMesh();
    out.idx.reserve(in.idx.size());
    out.ftex = in.ftex; out.fnode = in.fnode; out.patches = in.patches;
    out.verts.reserve(in.verts.size() + in.verts.size() / 4);
    out.vtex.reserve(out.verts.capacity());
    vcluster.clear();
    for (size_t f = 0; f < nf; f++) {
        uint32_t cid = fcluster[f];
        for (int k = 0; k < 3; k++) {
            uint32_t v = in.idx[f * 3 + k];
            uint32_t e = head[v];
            while (e != 0xffffffffu && entries[e].cid != cid) e = entries[e].next;
            if (e == 0xffffffffu) {
                entries.push_back(Entry{cid, (uint32_t)out.verts.size(), head[v]});
                e = head[v] = (uint32_t)entries.size() - 1;
                out.verts.push_back(in.verts[v]);
                out.vtex.push_back(in.vtex[v]);
                vcluster.push_back(cid);
                if (out.verts.size() > 65535) return false;
            }
            out.idx.push_back(entries[e].idx);
        }
    }
    return true;
}


// MCU rectangle [x0, x1) x [y0, y1) of a level-0 cluster: face bbox plus margin, snapped outwards.
struct McuRect { int64_t x0, y0, x1, y1; };
McuRect mcuRect(const Textures& tx, const Cluster& c, int margin) {
    const int64_t gw = ((int64_t)tx.width(c.tex, 0) + 15) / 16, gh = ((int64_t)tx.height(c.tex, 0) + 15) / 16;
    McuRect r;
    r.x0 = std::min(gw - 1, std::max<int64_t>(0, (int64_t)std::floor(c.x0) - margin) / 16);
    r.y0 = std::min(gh - 1, std::max<int64_t>(0, (int64_t)std::floor(c.y0) - margin) / 16);
    r.x1 = std::max(r.x0 + 1, std::min(gw, ((int64_t)std::ceil(c.x1) + margin + 15) / 16));
    r.y1 = std::max(r.y0 + 1, std::min(gh, ((int64_t)std::ceil(c.y1) + margin + 15) / 16));
    return r;
}

// Merges level-0 clusters of the same texture whose MCU rectangles overlap or touch when their joint
// rectangle is no larger than the two apart (snapping makes neighbours share MCUs). Remaps vcluster.
void mergeClusters(const Textures& tx, int margin, std::vector<Cluster>& clusters, std::vector<uint32_t>& vcluster) {
    const size_t n = clusters.size();
    std::vector<McuRect> r(n);
    for (size_t i = 0; i < n; i++) r[i] = mcuRect(tx, clusters[i], margin);
    std::vector<uint32_t> parent(n);
    for (size_t i = 0; i < n; i++) parent[i] = (uint32_t)i;
    std::vector<uint32_t> order;
    std::vector<char> alive(n, 1);
    auto area = [](const McuRect& a) { return (a.x1 - a.x0) * (a.y1 - a.y0); };
    for (int pass = 0; pass < 8; pass++) {
        order.clear();
        for (size_t i = 0; i < n; i++) if (alive[i]) order.push_back((uint32_t)i);
        std::sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) { return clusters[a].tex != clusters[b].tex ? clusters[a].tex < clusters[b].tex : r[a].x0 < r[b].x0; });
        bool changed = false;
        for (size_t oi = 0; oi < order.size(); oi++) {
            const uint32_t i = order[oi];
            if (!alive[i]) continue;
            for (size_t oj = oi + 1; oj < order.size(); oj++) {
                const uint32_t j = order[oj];
                if (clusters[j].tex != clusters[i].tex || r[j].x0 > r[i].x1) break;
                if (!alive[j] || r[j].y0 > r[i].y1 || r[i].y0 > r[j].y1) continue;
                McuRect u{std::min(r[i].x0, r[j].x0), std::min(r[i].y0, r[j].y0), std::max(r[i].x1, r[j].x1), std::max(r[i].y1, r[j].y1)};
                if (area(u) > area(r[i]) + area(r[j])) continue;
                r[i] = u;
                Cluster& a = clusters[i];
                const Cluster& b = clusters[j];
                a.x0 = std::min(a.x0, b.x0); a.y0 = std::min(a.y0, b.y0); a.x1 = std::max(a.x1, b.x1); a.y1 = std::max(a.y1, b.y1);
                alive[j] = 0;
                parent[j] = i;
                changed = true;
            }
        }
        if (!changed) break;
    }
    std::vector<uint32_t> remap(n, 0xffffffffu);
    std::vector<Cluster> kept;
    for (size_t i = 0; i < n; i++) if (alive[i]) { remap[i] = (uint32_t)kept.size(); kept.push_back(clusters[i]); }
    for (size_t i = 0; i < n; i++) {
        uint32_t k = (uint32_t)i;
        while (!alive[k]) k = parent[k];
        remap[i] = remap[k];
    }
    for (uint32_t& v : vcluster) if (v != 0xffffffffu) v = remap[v];
    clusters.swap(kept);
}

// Candidate atlas sizes (powers of two below 256, then multiples of 256), by increasing area.
std::vector<std::pair<uint32_t, uint32_t>> candidates(uint32_t minAtlas, uint32_t cap, double area, uint32_t maxSide) {
    std::vector<uint32_t> sides;
    for (uint32_t a = minAtlas; a < 256 && a <= cap; a <<= 1) sides.push_back(a);
    for (uint32_t a = 256; a <= cap; a += 256) sides.push_back(a);
    std::vector<std::pair<uint32_t, uint32_t>> cand;
    for (uint32_t w : sides)
        for (uint32_t h : sides)
            if ((double)w * h >= area && std::max(w, h) >= maxSide && w >= h / 2 && h >= w / 2) cand.push_back({w, h});
    std::sort(cand.begin(), cand.end(), [](const std::pair<uint32_t, uint32_t>& a, const std::pair<uint32_t, uint32_t>& b) { return (double)a.first * a.second < (double)b.first * b.second; });
    return cand;
}

// Packs rects (sizes in `unit` px) into the smallest candidate; positions returned in units.
bool pack(std::vector<stbrp_rect>& rects, uint32_t unit, uint32_t minAtlas, uint32_t cap, uint32_t& W, uint32_t& H) {
    double area = 0;
    uint32_t maxSide = 0;
    for (auto& r : rects) { area += (double)r.w * r.h * unit * unit; maxSide = std::max<uint32_t>(maxSide, std::max(r.w, r.h) * unit); }
    if (rects.empty()) { W = H = std::max(minAtlas, unit); return true; }
    std::vector<stbrp_node> nodes;
    for (auto& wh : candidates(minAtlas, cap, area, maxSide)) {
        const int w = (int)(wh.first / unit), h = (int)(wh.second / unit);
        nodes.resize(w + 16);
        stbrp_context ctx;
        stbrp_init_target(&ctx, w, h, nodes.data(), (int)nodes.size());
        std::vector<stbrp_rect> attempt(rects);
        if (stbrp_pack_rects(&ctx, attempt.data(), (int)attempt.size())) { rects.swap(attempt); W = wh.first; H = wh.second; return true; }
    }
    return false;
}

// 16x16 Y + 8x8 Cb/Cr of a planes texture at (x, y) (MCU origin), edge-replicated.
void fetchMcu(const jpeg::Planes& p, int64_t x, int64_t y, uint8_t* yb, uint8_t* cb, uint8_t* cr) {
    const int64_t w = p.w, h = p.h, cw = p.cw(), ch = p.ch();
    for (int j = 0; j < 16; j++) {
        const uint8_t* row = p.y.data() + (size_t)std::min<int64_t>(y + j, h - 1) * w;
        for (int i = 0; i < 16; i++) yb[j * 16 + i] = row[std::min<int64_t>(x + i, w - 1)];
    }
    for (int j = 0; j < 8; j++) {
        const size_t r = (size_t)std::min<int64_t>(y / 2 + j, ch - 1) * cw;
        for (int i = 0; i < 8; i++) {
            const size_t c = (size_t)std::min<int64_t>(x / 2 + i, cw - 1);
            cb[j * 8 + i] = p.cb[r + c];
            cr[j * 8 + i] = p.cr[r + c];
        }
    }
}

// Level-0 atlas in the DCT domain. Regions snap outwards to the 16 px MCU grid of their texture and
// keep that alignment in the atlas, so coded MCUs copy as is; empty MCUs are flat, coloured like the
// nearest region MCU. False when the regions do not fit (the caller falls back to pixels).
bool dctPlan(const Textures& tx, std::vector<Cluster>& clusters, const AtlasParams& p, AtlasPlan& plan, AtlasResult& out) {
    for (Cluster& c : clusters) {
        const McuRect r = mcuRect(tx, c, p.margin);
        c.px = r.x0 * 16; c.py = r.y0 * 16;
        c.pw = c.aw = (uint32_t)((r.x1 - r.x0) * 16);
        c.ph = c.ah = (uint32_t)((r.y1 - r.y0) * 16);
    }
    std::vector<stbrp_rect> rects(clusters.size());
    for (size_t i = 0; i < clusters.size(); i++) {
        memset(&rects[i], 0, sizeof(stbrp_rect));
        rects[i].id = (int)i; rects[i].w = (int)(clusters[i].pw / 16); rects[i].h = (int)(clusters[i].ph / 16);
    }
    uint32_t W = 0, H = 0;
    {
        perf::Scope _s(perf::Pack);
        if (!pack(rects, 16, p.min_atlas, p.max_atlas, W, H) && !(p.max_atlas_hard > p.max_atlas && pack(rects, 16, p.min_atlas, p.max_atlas_hard, W, H))) return false;
    }
    for (const stbrp_rect& r : rects) {
        Cluster& c = clusters[r.id];
        c.ax = r.x * 16; c.ay = r.y * 16;
        out.packedArea += (double)c.pw * c.ph;
    }
    plan.w = W; plan.h = H; plan.dct = true;
    out.w = W; out.h = H; out.dct = true;
    return true;
}

void dctRender(const Textures& tx, const std::vector<Cluster>& clusters, uint32_t W, uint32_t H, std::vector<uint8_t>& jpegOut) {
    const uint32_t gw = W / 16, gh = H / 16;
    std::vector<int32_t> owner((size_t)gw * gh, -1);
    for (size_t id = 0; id < clusters.size(); id++) {
        const Cluster& c = clusters[id];
        const int rx = c.ax / 16, ry = c.ay / 16, rw = (int)(c.pw / 16), rh = (int)(c.ph / 16);
        for (int j = 0; j < rh; j++)
            for (int i = 0; i < rw; i++) owner[(size_t)(ry + j) * gw + rx + i] = (int32_t)id;
    }
    // DC colour per atlas MCU (regions), then nearest fill of the empty ones
    const uint16_t (*q)[64] = tx.quant0();
    std::vector<int16_t> dc((size_t)gw * gh * 3, 0);
    std::vector<uint8_t> empty((size_t)gw * gh, 0);
    uint8_t yb[256], cb[64], cr[64];
    for (uint32_t gy = 0; gy < gh; gy++)
        for (uint32_t gx = 0; gx < gw; gx++) {
            const size_t g = (size_t)gy * gw + gx;
            const int32_t o = owner[g];
            if (o < 0) { empty[g] = 1; continue; }
            const Cluster& c = clusters[o];
            const int64_t sx = c.px + (int64_t)gx * 16 - c.ax, sy = c.py + (int64_t)gy * 16 - c.ay;
            if (tx.coded(c.tex)) {
                const jpeg::Coded& code = tx.code(c.tex);
                const jpeg::Mcu& m = code.mcus[(size_t)(sy / 16) * code.mcusX + (size_t)(sx / 16)];
                dc[g * 3] = (int16_t)((m.dc[0] + m.dc[1] + m.dc[2] + m.dc[3] + (m.dc[0] + m.dc[1] + m.dc[2] + m.dc[3] >= 0 ? 2 : -2)) / 4);
                dc[g * 3 + 1] = m.dc[4]; dc[g * 3 + 2] = m.dc[5];
            } else {
                fetchMcu(tx.planes(c.tex, 0), sx, sy, yb, cb, cr);
                int sy_ = 0, scb = 0, scr = 0;
                for (int i = 0; i < 256; i++) sy_ += yb[i];
                for (int i = 0; i < 64; i++) { scb += cb[i]; scr += cr[i]; }
                dc[g * 3] = (int16_t)std::lrint((sy_ / 256.0 - 128) * 8 / q[0][0]);
                dc[g * 3 + 1] = (int16_t)std::lrint((scb / 64.0 - 128) * 8 / q[1][0]);
                dc[g * 3 + 2] = (int16_t)std::lrint((scr / 64.0 - 128) * 8 / q[1][0]);
            }
        }
    {
        // chamfer over the MCU grid carrying the 3 DC values
        const uint16_t INF = 0xffff;
        std::vector<uint16_t> dist((size_t)gw * gh);
        bool any = false;
        for (size_t g = 0; g < dist.size(); g++) { dist[g] = empty[g] ? INF : 0; any |= !empty[g]; }
        auto relax = [&](size_t i, size_t j, uint16_t cost) {
            if (dist[j] == INF) return;
            uint32_t d = std::min<uint32_t>((uint32_t)dist[j] + cost, INF - 1);
            if (d < dist[i]) { dist[i] = (uint16_t)d; memcpy(&dc[i * 3], &dc[j * 3], 6); }
        };
        if (any) {
            for (uint32_t y = 0; y < gh; y++)
                for (uint32_t x = 0; x < gw; x++) {
                    size_t i = (size_t)y * gw + x;
                    if (!empty[i]) continue;
                    if (x > 0) relax(i, i - 1, 3);
                    if (y > 0) { relax(i, i - gw, 3); if (x > 0) relax(i, i - gw - 1, 4); if (x + 1 < gw) relax(i, i - gw + 1, 4); }
                }
            for (uint32_t y = gh; y-- > 0;)
                for (uint32_t x = gw; x-- > 0;) {
                    size_t i = (size_t)y * gw + x;
                    if (!empty[i]) continue;
                    if (x + 1 < gw) relax(i, i + 1, 3);
                    if (y + 1 < gh) { relax(i, i + gw, 3); if (x + 1 < gw) relax(i, i + gw + 1, 4); if (x > 0) relax(i, i + gw - 1, 4); }
                }
        }
    }
    static thread_local jpeg::Writer wr;
    alignas(32) int16_t blocks[6][64];
    alignas(32) float rq[2][64];
    jpeg::reciprocals(q[0], rq[0]);
    jpeg::reciprocals(q[1], rq[1]);
    {
        perf::Scope _s(perf::DctAtlas);
        wr.begin(W, H, q);
        for (uint32_t gy = 0; gy < gh; gy++)
            for (uint32_t gx = 0; gx < gw;) {
                const size_t g = (size_t)gy * gw + gx;
                const int32_t o = owner[g];
                if (o < 0) { wr.flatMcu(dc[g * 3], dc[g * 3 + 1], dc[g * 3 + 2]); gx++; continue; }
                const Cluster& c = clusters[o];
                const int64_t sx = c.px + (int64_t)gx * 16 - c.ax, sy = c.py + (int64_t)gy * 16 - c.ay;
                if (tx.coded(c.tex)) {
                    // the rest of this region's row is consecutive in the store
                    uint32_t run = 1;
                    while (gx + run < gw && owner[g + run] == o) run++;
                    const jpeg::Coded& code = tx.code(c.tex);
                    wr.copyMcus(code, &code.mcus[(size_t)(sy / 16) * code.mcusX + (size_t)(sx / 16)], run);
                    gx += run;
                } else {
                    fetchMcu(tx.planes(c.tex, 0), sx, sy, yb, cb, cr);
                    for (int b = 0; b < 4; b++) jpeg::fdctQuant(yb + (b >> 1) * 128 + (b & 1) * 8, 16, rq[0], blocks[b]);
                    jpeg::fdctQuant(cb, 8, rq[1], blocks[4]);
                    jpeg::fdctQuant(cr, 8, rq[1], blocks[5]);
                    wr.codedMcu(blocks);
                    gx++;
                }
            }
        wr.finish(jpegOut);
    }
}

// Box downscale of planes by 2^k (rounding sizes up); tmp is scratch.
void downscalePlanes(jpeg::Planes& p, jpeg::Planes& tmp, int k) {
    for (int i = 0; i < k; i++) {
        resamplePlanes(p, (p.w + 1) / 2, (p.h + 1) / 2, tmp);
        std::swap(p, tmp);
    }
}

// Pixel atlas: regions read as YCbCr planes (even-aligned so chroma maps 1:1), unused space filled
// with the nearest region colours, then encoded.
bool pixelPlan(const Textures& tx, std::vector<Cluster>& clusters, const AtlasParams& p, AtlasPlan& plan, AtlasResult& out, std::string& err) {
    for (Cluster& c : clusters) {
        const int64_t w = tx.width(c.tex, p.level), h = tx.height(c.tex, p.level);
        int64_t x0 = (int64_t)std::floor(c.x0) - p.margin, x1 = (int64_t)std::ceil(c.x1) + p.margin;
        int64_t y0 = (int64_t)std::floor(c.y0) - p.margin, y1 = (int64_t)std::ceil(c.y1) + p.margin;
        x0 = std::max<int64_t>(x0, -p.margin); y0 = std::max<int64_t>(y0, -p.margin);
        x1 = std::min<int64_t>(x1, w + p.margin); y1 = std::min<int64_t>(y1, h + p.margin);
        if (x1 <= x0) x1 = x0 + 1;
        if (y1 <= y0) y1 = y0 + 1;
        x0 = x0 & ~3; y0 = y0 & ~3;
        c.px = x0; c.py = y0;
        c.pw = (uint32_t)(x1 - x0);
        c.ph = (uint32_t)(y1 - y0);
    }
    std::vector<stbrp_rect> rects;
    uint32_t W = 0, H = 0;
    int downscale = 0;
    bool packed = false;
    const uint32_t hardMax = std::max(p.max_atlas_hard, p.max_atlas);
    {
        perf::Scope _s(perf::Pack);
        for (uint32_t cap : {p.max_atlas, hardMax}) {
            for (downscale = 0; downscale <= 2 && !packed; downscale++) {
                rects.assign(clusters.size(), stbrp_rect());
                for (size_t i = 0; i < clusters.size(); i++) {
                    Cluster& c = clusters[i];
                    const uint32_t f = 1u << downscale;
                    c.aw = (((c.pw + f - 1) / f) + 1) & ~1u;
                    c.ah = (((c.ph + f - 1) / f) + 1) & ~1u;
                    memset(&rects[i], 0, sizeof(stbrp_rect));
                    rects[i].id = (int)i; rects[i].w = (int)c.aw; rects[i].h = (int)c.ah;
                }
                packed = pack(rects, 1, p.min_atlas, cap, W, H);
                if (packed) break;
            }
            if (packed || cap == hardMax) break;
        }
    }
    if (!packed) { err = "node texture regions do not fit a " + std::to_string(hardMax) + " atlas even after 4x downscale; lower --max-texels"; return false; }
    out.downscale = downscale;
    for (const stbrp_rect& r : rects) {
        Cluster& c = clusters[r.id];
        c.ax = r.x; c.ay = r.y;
        out.packedArea += (double)c.aw * c.ah;
    }
    plan.w = W; plan.h = H; plan.downscale = downscale; plan.dct = false;
    out.w = W; out.h = H;
    return true;
}

void pixelRender(const Textures& tx, const std::vector<Cluster>& clusters, int level, uint32_t W, uint32_t H, int downscale, int quality, std::vector<uint8_t>& jpegOut) {
    static thread_local jpeg::Planes atlas;   // per-thread scratch: capacity is kept between nodes
    atlas.resize(W, H);
    std::fill(atlas.y.begin(), atlas.y.end(), 127);
    std::fill(atlas.cb.begin(), atlas.cb.end(), 128);
    std::fill(atlas.cr.begin(), atlas.cr.end(), 128);
    static thread_local Bytes unused;
    unused.assign((size_t)W * H, 1);
    static thread_local jpeg::Planes region, scratch;
    for (const Cluster& c : clusters) {
        const uint32_t f = 1u << downscale;
        {
            perf::Scope _s(perf::ReadRegion);
            tx.readRegion(c.tex, level, c.px, c.py, c.aw * f, c.ah * f, region);
        }
        if (downscale) { perf::Scope _s(perf::Downscale); downscalePlanes(region, scratch, downscale); }
        perf::Scope _s(perf::Blit);
        for (uint32_t y = 0; y < c.ah; y++) {
            memcpy(atlas.y.data() + (size_t)(c.ay + y) * W + c.ax, region.y.data() + (size_t)y * region.w, c.aw);
            memset(unused.data() + (size_t)(c.ay + y) * W + c.ax, 0, c.aw);
        }
        const uint32_t acw = atlas.cw(), rcw = region.cw();
        for (uint32_t y = 0; y < c.ah / 2; y++) {
            memcpy(atlas.cb.data() + (size_t)(c.ay / 2 + y) * acw + c.ax / 2, region.cb.data() + (size_t)y * rcw, c.aw / 2);
            memcpy(atlas.cr.data() + (size_t)(c.ay / 2 + y) * acw + c.ax / 2, region.cr.data() + (size_t)y * rcw, c.aw / 2);
        }
    }
    {
        perf::Scope _s(perf::Fill);
        fillBlocks(atlas.y.data(), W, H, unused.data());
        const uint32_t cw = atlas.cw(), chh = atlas.ch();
        static thread_local Bytes cmask;
        cmask.resize((size_t)cw * chh);
        for (uint32_t y = 0; y < chh; y++)
            for (uint32_t x = 0; x < cw; x++) cmask[(size_t)y * cw + x] = unused[(size_t)(2 * y) * W + 2 * x];
        fillBlocks(atlas.cb.data(), cw, chh, cmask.data());
        fillBlocks(atlas.cr.data(), cw, chh, cmask.data());
    }
    { perf::Scope _s(perf::PixelEncode); jpeg::encodePlanes(atlas, quality, jpegOut); }
}

} // namespace

bool planAtlas(NodeMesh& m, const Textures& tx, const AtlasParams& p, AtlasPlan& plan, AtlasResult& out, std::string& err) {
    out = AtlasResult();
    plan = AtlasPlan();
    plan.level = p.level; plan.quality = p.quality;
    if (m.verts.empty() || m.faceCount() == 0) { err = "empty mesh"; return false; }
    for (auto& v : m.verts) {   // wrap into [0,1] per vertex (rare: ODM UVs are already inside)
        if (v.uv.x < 0 || v.uv.x > 1) v.uv.x = v.uv.x - std::floor(v.uv.x);
        if (v.uv.y < 0 || v.uv.y > 1) v.uv.y = v.uv.y - std::floor(v.uv.y);
    }

    // 1. cluster faces by texture block (doubling the block if the vertex split would overflow uint16)
    NodeMesh split;
    std::vector<Cluster>& clusters = plan.regions;
    std::vector<uint32_t> vcluster;
    bool ok = false;
    {
        perf::Scope _s(perf::Cluster);
        for (double minCell = std::max(8u, p.min_region); minCell <= (1u << 20); minCell *= 2) {
            if (clusterFaces(m, tx, p.level, minCell, std::max<double>(minCell, p.max_region), split, clusters, vcluster)) { ok = true; break; }
        }
    }
    if (!ok) { err = "vertex split for the atlas exceeds 65535 vertices"; return false; }
    m = std::move(split);
    const size_t nv = m.verts.size(), nf = m.faceCount();
    out.clusters = (uint32_t)clusters.size();

    // 2. pack + assemble
    if (p.level == 0) mergeClusters(tx, p.margin, clusters, vcluster);
    out.clusters = (uint32_t)clusters.size();
    if (!(p.level == 0 && dctPlan(tx, clusters, p, plan, out))) {
        out.packedArea = 0;
        if (!pixelPlan(tx, clusters, p, plan, out, err)) return false;
    }
    const uint32_t atlasW = out.w, atlasH = out.h;

    // 3. rewrite UVs into atlas space (image convention: v grows downwards)
    const float invW = 1.0f / atlasW, invH = 1.0f / atlasH;
    const float scale = 1.0f / (float)(1u << out.downscale);
    for (uint32_t v = 0; v < nv; v++) {
        Vec2& uv = m.verts[v].uv;
        if (vcluster[v] == 0xffffffffu) { uv = Vec2(0.5f, 0.5f); continue; }
        const Cluster& c = clusters[vcluster[v]];
        const double w = tx.width(c.tex, p.level), h = tx.height(c.tex, p.level);
        double x = uv.x * w - c.px, y = uv.y * h - c.py;
        uv.x = (float)((c.ax + x * scale) * invW);
        uv.y = (float)((c.ay + y * scale) * invH);
    }

    for (size_t f = 0; f < nf; f++) {
        if (m.ftex[f] == NO_TEX) continue;
        const Vec2& a = m.verts[m.idx[f * 3]].uv; const Vec2& b = m.verts[m.idx[f * 3 + 1]].uv; const Vec2& c = m.verts[m.idx[f * 3 + 2]].uv;
        double ux = (b.x - a.x) * atlasW, uy = (b.y - a.y) * atlasH, vx = (c.x - a.x) * atlasW, vy = (c.y - a.y) * atlasH;
        out.faceTexels += std::fabs(ux * vy - uy * vx) * 0.5;
    }

    // 4. texel error (Nexus metric, measured anisotropically): RMS over edges of edge_len / clamp(texels, 1, sqrt(10))
    double acc = 0;
    size_t nedges = 0;
    for (size_t f = 0; f < nf; f++) {
        for (int k = 0; k < 3; k++) {
            const Vtx& a = m.verts[m.idx[f * 3 + k]];
            const Vtx& b = m.verts[m.idx[f * 3 + (k + 1) % 3]];
            double edge2 = dot(a.p - b.p, a.p - b.p);
            double du = (a.uv.x - b.uv.x) * atlasW, dv = (a.uv.y - b.uv.y) * atlasH;
            double pixel2 = du * du + dv * dv;
            if (pixel2 > 10) pixel2 = 10;
            acc += pixel2 < 1 ? edge2 : edge2 / pixel2;
            nedges++;
        }
    }
    out.error = nedges ? (float)std::sqrt(acc / nedges) : 0.f;
    return true;
}

void renderAtlas(const Textures& tx, const AtlasPlan& plan, std::vector<uint8_t>& jpeg) {
    if (plan.dct) dctRender(tx, plan.regions, plan.w, plan.h, jpeg);
    else pixelRender(tx, plan.regions, plan.level, plan.w, plan.h, plan.downscale, plan.quality, jpeg);
}

} // namespace cnxt
