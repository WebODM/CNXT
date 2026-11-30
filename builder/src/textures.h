// Source textures in memory. Level 0 is either a DCT-domain store (baseline 4:2:0 JPEG sources,
// re-coded once for the output quantization) or YCbCr 4:2:0 planes (any other image). Coarser
// levels are YCbCr 4:2:0 planes, one level at a time: w_L = max(1, round(w0 * scale^L)).
#pragma once
#include "jpeg.h"
#include "thread_pool.h"
#include <cstdint>
#include <string>
#include <vector>

namespace cnxt {

class Textures {
public:
    Textures(ThreadPool& pool) : pool_(pool) {}
    void init(const std::vector<std::pair<uint32_t, uint32_t>>& sizes, double levelScale, int quality0);
    uint32_t append(uint32_t w, uint32_t h);
    size_t count() const { return tex_.size(); }

    // Level 0 from an image in memory. JPEGs that qualify are re-coded in the DCT domain (and their
    // level 1 is produced on the way); anything else is decoded to planes. Thread-safe across ids.
    bool addEncoded(uint32_t id, const uint8_t* data, size_t size, bool fillBlack, std::string& err, bool& fast);
    // Level 0 from 8-bit RGB (w*h*3, top-down). Thread-safe across ids.
    void addRgb(uint32_t id, uint32_t w, uint32_t h, const uint8_t* rgb, bool fillBlack);

    uint32_t width(uint32_t tex, int level) const { const Tex& t = tex_[tex]; return (size_t)level < t.ws.size() ? t.ws[level] : scaled(t.w0, level); }
    uint32_t height(uint32_t tex, int level) const { const Tex& t = tex_[tex]; return (size_t)level < t.hs.size() ? t.hs[level] : scaled(t.h0, level); }

    bool coded(uint32_t tex) const { return !tex_[tex].code.mcus.empty(); }
    const jpeg::Coded& code(uint32_t tex) const { return tex_[tex].code; }
    const uint16_t (*quant0() const)[64] { return q0_; }
    // Planes of `level`: 0 only for textures that are not coded; >= 1 once built.
    const jpeg::Planes& planes(uint32_t tex, int level) const;

    // Builds `level` (>= 1) from the previous level. Parallel over textures.
    void buildLevel(int level);
    // Frees level-0 data (DCT stores and level-0 planes).
    void dropLevel0();

    // Copies a w x h region at (x, y) of `level` into `out` (edge-replicated outside the texture).
    // x, y and w, h must be even so chroma maps 1:1.
    void readRegion(uint32_t tex, int level, int64_t x, int64_t y, uint32_t w, uint32_t h, jpeg::Planes& out) const;

    uint64_t bytes() const;

private:
    struct Tex {
        uint32_t w0 = 0, h0 = 0;
        std::vector<uint32_t> ws, hs;   // per-level sizes
        jpeg::Coded code;          // level 0 in the DCT domain, or empty
        jpeg::Planes p0;           // level 0 planes when not coded
        std::vector<jpeg::Planes> lv;   // coarse levels (index = level; [0] unused)
    };
    uint32_t scaled(uint32_t v, int level) const;
    void sizes(Tex& t);
    ThreadPool& pool_;
    std::vector<Tex> tex_;
    double scale_ = 0.5;
    uint16_t q0_[2][64];
};

// Planes helpers
void rgbToPlanes(const uint8_t* rgb, uint32_t w, uint32_t h, jpeg::Planes& out);
// Area resample (2x2 box when the target is exactly half, rounded up).
void resamplePlane(const uint8_t* src, uint32_t sw, uint32_t sh, uint8_t* dst, uint32_t dw, uint32_t dh);
void resamplePlanes(const jpeg::Planes& src, uint32_t dw, uint32_t dh, jpeg::Planes& dst);
// Nearest fill of masked samples (mask non-zero = fill), single channel, two-pass chamfer.
void fillNearest(uint8_t* plane, uint32_t w, uint32_t h, const uint8_t* mask);
// Cheaper fill for JPEG output: inside 8x8 blocks holding used samples, masked samples take the
// nearest used sample of the block; empty blocks become flat with the mean of the nearest used block.
void fillBlocks(uint8_t* plane, uint32_t w, uint32_t h, const uint8_t* mask);

} // namespace cnxt
