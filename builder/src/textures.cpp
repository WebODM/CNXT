#include "textures.h"
#include "perf.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#ifdef __AVX2__
#include <immintrin.h>
#endif

namespace cnxt {

void Textures::init(const std::vector<std::pair<uint32_t, uint32_t>>& sizes, double levelScale, int quality0) {
    tex_.clear();
    tex_.resize(sizes.size());
    scale_ = levelScale;
    for (size_t i = 0; i < sizes.size(); i++) { tex_[i].w0 = sizes[i].first; tex_[i].h0 = sizes[i].second; this->sizes(tex_[i]); }
    jpeg::qualityTables(quality0, q0_);
}

uint32_t Textures::append(uint32_t w, uint32_t h) {
    tex_.emplace_back();
    tex_.back().w0 = w; tex_.back().h0 = h;
    sizes(tex_.back());
    return (uint32_t)tex_.size() - 1;
}

uint32_t Textures::scaled(uint32_t v, int level) const {
    if (level <= 0) return v;
    uint32_t r = (uint32_t)std::lround((double)v * std::pow(scale_, level));
    return r < 1 ? 1 : r;
}

void Textures::sizes(Tex& t) {
    t.ws.resize(65); t.hs.resize(65);
    for (int l = 0; l < 65; l++) { t.ws[l] = scaled(t.w0, l); t.hs[l] = scaled(t.h0, l); }
}

const jpeg::Planes& Textures::planes(uint32_t tex, int level) const {
    const Tex& t = tex_[tex];
    return level == 0 ? t.p0 : t.lv[level];
}

bool Textures::addEncoded(uint32_t id, const uint8_t* data, size_t size, bool, std::string& err, bool& fast) {
    fast = false;
    jpeg::Info info;
    if (!jpeg::parse(data, size, info)) return false;
    Tex& t = tex_[id];
    if (info.w != t.w0 || info.h != t.h0) { err = "JPEG size differs from the probed size"; return false; }
    const bool half = std::fabs(scale_ - 0.5) < 1e-12;
    {
        perf::Scope _s(perf::PngDecode);
        t.lv.resize(2);
        if (!jpeg::transcode(info, q0_, t.code, half ? &t.lv[1] : nullptr, err)) { t.code.clear(); t.lv.clear(); return false; }
    }
    if (half && (t.lv[1].w != width(id, 1) || t.lv[1].h != height(id, 1))) t.lv[1].clear();
    fast = true;
    return true;
}

void Textures::addRgb(uint32_t id, uint32_t w, uint32_t h, const uint8_t* rgb, bool) {
    Tex& t = tex_[id];
    rgbToPlanes(rgb, w, h, t.p0);
}

void Textures::readRegion(uint32_t tex, int level, int64_t x, int64_t y, uint32_t w, uint32_t h, jpeg::Planes& out) const {
    const Tex& t = tex_[tex];
    out.resize(w, h);
    const int64_t sw = width(tex, level), sh = height(tex, level);
    const int64_t cx0 = std::max<int64_t>(0, std::min<int64_t>(x, sw - 1)), cx1 = std::max<int64_t>(cx0 + 1, std::min<int64_t>(x + w, sw));
    const int64_t cy0 = std::max<int64_t>(0, std::min<int64_t>(y, sh - 1)), cy1 = std::max<int64_t>(cy0 + 1, std::min<int64_t>(y + h, sh));
    // source planes covering [cx0, cx1) x [cy0, cy1): either the stored planes or decoded MCUs
    const jpeg::Planes* src;
    int64_t ox = 0, oy = 0;   // origin of src in texture pixels
    static thread_local jpeg::Planes dec;
    if (level == 0 && coded(tex)) {
        const jpeg::Coded& c = t.code;
        const uint32_t mx0 = (uint32_t)(cx0 / 16), mx1 = (uint32_t)((cx1 + 15) / 16), my0 = (uint32_t)(cy0 / 16), my1 = (uint32_t)((cy1 + 15) / 16);
        dec.resize((mx1 - mx0) * 16, (my1 - my0) * 16);
        uint8_t yb[256], cb[64], cr[64];
        for (uint32_t my = my0; my < my1; my++)
            for (uint32_t mx = mx0; mx < mx1; mx++) {
                jpeg::decodeMcu(c, c.mcus[(size_t)my * c.mcusX + mx], q0_, yb, cb, cr);
                const size_t dx = (mx - mx0) * 16, dy = (my - my0) * 16, cw = dec.cw();
                for (int j = 0; j < 16; j++) memcpy(dec.y.data() + (dy + j) * dec.w + dx, yb + j * 16, 16);
                for (int j = 0; j < 8; j++) {
                    memcpy(dec.cb.data() + (dy / 2 + j) * cw + dx / 2, cb + j * 8, 8);
                    memcpy(dec.cr.data() + (dy / 2 + j) * cw + dx / 2, cr + j * 8, 8);
                }
            }
        src = &dec; ox = mx0 * 16; oy = my0 * 16;
    } else {
        src = level == 0 ? &t.p0 : &t.lv[level];
    }
    const uint32_t scw = src->cw(), dcw = out.cw();
    for (uint32_t r = 0; r < h; r++) {
        const int64_t sy = std::max(cy0, std::min<int64_t>(y + r, cy1 - 1)) - oy;
        const uint8_t* srow = src->y.data() + (size_t)sy * src->w;
        uint8_t* orow = out.y.data() + (size_t)r * w;
        if (x >= cx0 && x + w <= cx1) { memcpy(orow, srow + (x - ox), w); continue; }
        for (uint32_t c = 0; c < w; c++) orow[c] = srow[std::max(cx0, std::min<int64_t>(x + c, cx1 - 1)) - ox];
    }
    const int64_t ccx0 = cx0 / 2, ccx1 = (cx1 + 1) / 2, ccy0 = cy0 / 2, ccy1 = (cy1 + 1) / 2;
    const int64_t hx = x / 2, hy = y / 2;   // x, y even
    for (uint32_t r = 0; r < out.ch(); r++) {
        const int64_t sy = std::max(ccy0, std::min<int64_t>(hy + r, ccy1 - 1)) - oy / 2;
        for (int p = 0; p < 2; p++) {
            const uint8_t* srow = (p ? src->cr : src->cb).data() + (size_t)sy * scw;
            uint8_t* orow = (p ? out.cr : out.cb).data() + (size_t)r * dcw;
            if (hx >= ccx0 && hx + dcw <= ccx1) { memcpy(orow, srow + (hx - ox / 2), dcw); continue; }
            for (uint32_t c = 0; c < dcw; c++) orow[c] = srow[std::max(ccx0, std::min<int64_t>(hx + c, ccx1 - 1)) - ox / 2];
        }
    }
}

void Textures::buildLevel(int level) {
    pool_.parallelFor(tex_.size(), [&](size_t i) {
        Tex& t = tex_[i];
        if (t.w0 == 0) return;
        if (t.lv.size() <= (size_t)level) t.lv.resize(level + 1);
        if (!t.lv[level].y.empty()) return;
        perf::Scope _s(perf::Pyramid);
        const uint32_t dw = width((uint32_t)i, level), dh = height((uint32_t)i, level);
        if (level >= 2) {
            resamplePlanes(t.lv[level - 1], dw, dh, t.lv[level]);
        } else if (!t.code.mcus.empty()) {
            jpeg::Planes full;
            readRegion((uint32_t)i, 0, 0, 0, (t.w0 + 1) & ~1u, (t.h0 + 1) & ~1u, full);
            resamplePlanes(full, dw, dh, t.lv[level]);
        } else {
            resamplePlanes(t.p0, dw, dh, t.lv[level]);
        }
    });
}

void Textures::dropLevel0() {
    for (Tex& t : tex_) { t.code.clear(); t.p0.clear(); }
}

uint64_t Textures::bytes() const {
    uint64_t b = 0;
    for (const Tex& t : tex_) {
        b += t.code.bits.size() + t.code.mcus.size() * sizeof(jpeg::Mcu) + t.p0.y.size() * 3 / 2;
        for (const jpeg::Planes& p : t.lv) b += p.y.size() * 3 / 2;
    }
    return b;
}

// ---------------------------------------------------------------- planes helpers

void rgbToPlanes(const uint8_t* rgb, uint32_t w, uint32_t h, jpeg::Planes& out) {
    out.resize(w, h);
    const uint32_t cw = out.cw(), ch = out.ch();
    for (uint32_t y = 0; y < h; y++) {
        const uint8_t* s = rgb + (size_t)y * w * 3;
        uint8_t* d = out.y.data() + (size_t)y * w;
        for (uint32_t x = 0; x < w; x++) {
            float v = 0.299f * s[x * 3] + 0.587f * s[x * 3 + 1] + 0.114f * s[x * 3 + 2];
            d[x] = (uint8_t)std::min(255.f, v + 0.5f);
        }
    }
    for (uint32_t cy = 0; cy < ch; cy++) {
        for (uint32_t cx = 0; cx < cw; cx++) {
            float cb = 0, cr = 0;
            int n = 0;
            for (uint32_t dy = 0; dy < 2; dy++)
                for (uint32_t dx = 0; dx < 2; dx++) {
                    uint32_t x = cx * 2 + dx, y = cy * 2 + dy;
                    if (x >= w || y >= h) continue;
                    const uint8_t* p = rgb + ((size_t)y * w + x) * 3;
                    cb += -0.168736f * p[0] - 0.331264f * p[1] + 0.5f * p[2];
                    cr += 0.5f * p[0] - 0.418688f * p[1] - 0.081312f * p[2];
                    n++;
                }
            out.cb[(size_t)cy * cw + cx] = (uint8_t)std::max(0.f, std::min(255.f, cb / n + 128.5f));
            out.cr[(size_t)cy * cw + cx] = (uint8_t)std::max(0.f, std::min(255.f, cr / n + 128.5f));
        }
    }
}

void resamplePlane(const uint8_t* src, uint32_t sw, uint32_t sh, uint8_t* dst, uint32_t dw, uint32_t dh) {
    if (dw == (sw + 1) / 2 && dh == (sh + 1) / 2) {
        for (uint32_t y = 0; y < dh; y++) {
            const uint8_t* a = src + (size_t)(2 * y) * sw;
            const uint8_t* b = src + (size_t)std::min(2 * y + 1, sh - 1) * sw;
            uint8_t* o = dst + (size_t)y * dw;
            uint32_t x = 0;
#ifdef __AVX2__
            const __m256i ones = _mm256_set1_epi8(1), two = _mm256_set1_epi16(2);
            for (; x + 16 <= sw / 2; x += 16) {
                __m256i ra = _mm256_loadu_si256((const __m256i*)(a + 2 * x)), rb = _mm256_loadu_si256((const __m256i*)(b + 2 * x));
                __m256i s = _mm256_add_epi16(_mm256_add_epi16(_mm256_maddubs_epi16(ra, ones), _mm256_maddubs_epi16(rb, ones)), two);
                s = _mm256_srli_epi16(s, 2);
                __m256i p = _mm256_packus_epi16(s, s);
                p = _mm256_permute4x64_epi64(p, 0x08);
                _mm_storeu_si128((__m128i*)(o + x), _mm256_castsi256_si128(p));
            }
            {
                const __m128i ones1 = _mm_set1_epi8(1), two1 = _mm_set1_epi16(2);
                for (; x + 8 <= sw / 2; x += 8) {
                    __m128i ra = _mm_loadu_si128((const __m128i*)(a + 2 * x)), rb = _mm_loadu_si128((const __m128i*)(b + 2 * x));
                    __m128i s = _mm_srli_epi16(_mm_add_epi16(_mm_add_epi16(_mm_maddubs_epi16(ra, ones1), _mm_maddubs_epi16(rb, ones1)), two1), 2);
                    _mm_storel_epi64((__m128i*)(o + x), _mm_packus_epi16(s, s));
                }
            }
#endif
            for (; x < dw; x++) {
                uint32_t x0 = 2 * x, x1 = std::min(2 * x + 1, sw - 1);
                o[x] = (uint8_t)((a[x0] + a[x1] + b[x0] + b[x1] + 2) >> 2);
            }
        }
        return;
    }
    const double sx = (double)sw / dw, sy = (double)sh / dh;
    struct Tap { uint32_t start, count, off; };
    std::vector<Tap> hs(dw);
    std::vector<float> hw;
    for (uint32_t x = 0; x < dw; x++) {
        double a = x * sx, b = (x + 1) * sx;
        uint32_t s0 = (uint32_t)std::floor(a), s1 = std::min(sw, (uint32_t)std::ceil(b));
        if (s0 >= s1) s0 = s1 - 1;
        hs[x] = {s0, s1 - s0, (uint32_t)hw.size()};
        double total = 0;
        for (uint32_t s = s0; s < s1; s++) { double c = std::max(0.0, std::min(b, s + 1.0) - std::max(a, (double)s)); hw.push_back((float)c); total += c; }
        if (total <= 0) total = 1;
        for (uint32_t s = 0; s < s1 - s0; s++) hw[hs[x].off + s] = (float)(hw[hs[x].off + s] / total);
    }
    std::vector<float> acc(dw), hrow(dw);
    for (uint32_t y = 0; y < dh; y++) {
        double a = y * sy, b = (y + 1) * sy;
        uint32_t r0 = (uint32_t)std::floor(a), r1 = std::min(sh, (uint32_t)std::ceil(b));
        if (r0 >= r1) r0 = r1 - 1;
        std::fill(acc.begin(), acc.end(), 0.f);
        double total = 0;
        for (uint32_t r = r0; r < r1; r++) {
            double c = std::min(b, r + 1.0) - std::max(a, (double)r);
            if (c <= 0) continue;
            total += c;
            const uint8_t* srow = src + (size_t)r * sw;
            for (uint32_t x = 0; x < dw; x++) {
                const Tap& t = hs[x];
                float v = 0;
                for (uint32_t k = 0; k < t.count; k++) v += hw[t.off + k] * srow[t.start + k];
                acc[x] += (float)c * v;
            }
        }
        float inv = total > 0 ? (float)(1.0 / total) : 1.f;
        uint8_t* o = dst + (size_t)y * dw;
        for (uint32_t x = 0; x < dw; x++) o[x] = (uint8_t)std::min(255.f, std::max(0.f, acc[x] * inv + 0.5f));
    }
}

void resamplePlanes(const jpeg::Planes& src, uint32_t dw, uint32_t dh, jpeg::Planes& dst) {
    dst.resize(dw, dh);
    resamplePlane(src.y.data(), src.w, src.h, dst.y.data(), dw, dh);
    resamplePlane(src.cb.data(), src.cw(), src.ch(), dst.cb.data(), dst.cw(), dst.ch());
    resamplePlane(src.cr.data(), src.cw(), src.ch(), dst.cr.data(), dst.cw(), dst.ch());
}

void fillNearest(uint8_t* p, uint32_t w, uint32_t h, const uint8_t* mask) {
    if (w == 0 || h == 0) return;
    const size_t n = (size_t)w * h;
    const uint16_t INF = 0xffff;
    uint16_t small[64];
    std::vector<uint16_t> big;
    uint16_t* dist = small;
    if (n > 64) { big.resize(n); dist = big.data(); }
    size_t masked = 0;
    for (size_t i = 0; i < n; i++) { dist[i] = mask[i] ? INF : 0; masked += mask[i] ? 1 : 0; }
    if (masked == 0 || masked == n) return;
    auto relax = [&](size_t i, size_t j, uint16_t cost) {
        if (dist[j] == INF) return;
        uint32_t d = std::min<uint32_t>((uint32_t)dist[j] + cost, INF - 1);
        if (d < dist[i]) { dist[i] = (uint16_t)d; p[i] = p[j]; }
    };
    for (uint32_t y = 0; y < h; y++) {
        for (uint32_t x = 0; x < w; x++) {
            size_t i = (size_t)y * w + x;
            if (!mask[i]) continue;
            if (x > 0) relax(i, i - 1, 3);
            if (y > 0) {
                relax(i, i - w, 3);
                if (x > 0) relax(i, i - w - 1, 4);
                if (x + 1 < w) relax(i, i - w + 1, 4);
            }
        }
    }
    for (uint32_t yy = h; yy-- > 0;) {
        for (uint32_t xx = w; xx-- > 0;) {
            size_t i = (size_t)yy * w + xx;
            if (!mask[i]) continue;
            if (xx + 1 < w) relax(i, i + 1, 3);
            if (yy + 1 < h) {
                relax(i, i + w, 3);
                if (xx + 1 < w) relax(i, i + w + 1, 4);
                if (xx > 0) relax(i, i + w - 1, 4);
            }
        }
    }
}

void fillBlocks(uint8_t* p, uint32_t w, uint32_t h, const uint8_t* mask) {
    if (w == 0 || h == 0) return;
    const uint32_t bw = (w + 7) / 8, bh = (h + 7) / 8;
    std::vector<uint8_t> state((size_t)bw * bh);   // 0 full, 1 partial, 2 empty
    std::vector<uint8_t> mean((size_t)bw * bh);
    uint8_t blk[64], bm[64];
    bool any = false;
    const uint64_t ALL = 0x0101010101010101ull;   // mask bytes are 0 or 1
    for (uint32_t by = 0; by < bh; by++)
        for (uint32_t bx = 0; bx < bw; bx++) {
            const uint32_t x0 = bx * 8, y0 = by * 8, nw = std::min(8u, w - x0), nh = std::min(8u, h - y0);
            const size_t b = (size_t)by * bw + bx;
            uint32_t used = 0, sum = 0;
            bool full = true, empty = true;
            if (nw == 8) {
                for (uint32_t j = 0; j < nh; j++) {
                    const size_t row = (size_t)(y0 + j) * w + x0;
                    uint64_t m, px;
                    memcpy(&m, mask + row, 8);
                    memcpy(&px, p + row, 8);
                    if (m == 0) {
                        empty = false;
                        used += 8;
                        uint64_t s = (px & 0x00ff00ff00ff00ffull) + ((px >> 8) & 0x00ff00ff00ff00ffull);
                        s = (s & 0x0000ffff0000ffffull) + ((s >> 16) & 0x0000ffff0000ffffull);
                        sum += (uint32_t)((s & 0xffffffffull) + (s >> 32));
                    } else if (m == ALL) {
                        full = false;
                    } else {
                        full = false; empty = false;
                        for (uint32_t i = 0; i < 8; i++) if (!mask[row + i]) { used++; sum += p[row + i]; }
                    }
                }
            } else {
                for (uint32_t j = 0; j < nh; j++) {
                    const size_t row = (size_t)(y0 + j) * w + x0;
                    for (uint32_t i = 0; i < nw; i++) { if (!mask[row + i]) { used++; sum += p[row + i]; } }
                }
                empty = used == 0;
                full = used == nw * nh;
            }
            if (empty) { state[b] = 2; continue; }
            any = true;
            mean[b] = (uint8_t)((sum + used / 2) / used);
            if (full) { state[b] = 0; continue; }
            state[b] = 1;
            for (uint32_t j = 0; j < nh; j++)
                for (uint32_t i = 0; i < nw; i++) { blk[j * nw + i] = p[(size_t)(y0 + j) * w + x0 + i]; bm[j * nw + i] = mask[(size_t)(y0 + j) * w + x0 + i]; }
            fillNearest(blk, nw, nh, bm);
            for (uint32_t j = 0; j < nh; j++)
                for (uint32_t i = 0; i < nw; i++) p[(size_t)(y0 + j) * w + x0 + i] = blk[j * nw + i];
        }
    if (!any) return;
    std::vector<uint8_t> emask(state.size());
    for (size_t b = 0; b < state.size(); b++) emask[b] = state[b] == 2;
    fillNearest(mean.data(), bw, bh, emask.data());
    for (uint32_t by = 0; by < bh; by++)
        for (uint32_t bx = 0; bx < bw; bx++) {
            const size_t b = (size_t)by * bw + bx;
            if (state[b] != 2) continue;
            const uint32_t x0 = bx * 8, y0 = by * 8, nw = std::min(8u, w - x0), nh = std::min(8u, h - y0);
            for (uint32_t j = 0; j < nh; j++) memset(p + (size_t)(y0 + j) * w + x0, mean[b], nw);
        }
}

} // namespace cnxt
