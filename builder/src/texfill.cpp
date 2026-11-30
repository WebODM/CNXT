#include "texfill.h"
#include <cstring>

namespace cnxt {

void fillMaskedNearest(uint8_t* rgb, uint32_t w, uint32_t h, const std::vector<uint8_t>& mask) {
    if (w == 0 || h == 0) return;
    const size_t n = (size_t)w * h;
    const uint16_t INF = 0xffff;
    std::vector<uint16_t> dist(n);
    size_t masked = 0;
    for (size_t i = 0; i < n; i++) { dist[i] = mask[i] ? INF : 0; masked += mask[i] ? 1 : 0; }
    if (masked == 0 || masked == n) return;
    auto relax = [&](size_t i, size_t j, uint16_t cost) {
        if (dist[j] == INF) return;
        uint32_t d = (uint32_t)dist[j] + cost;
        if (d < dist[i]) { dist[i] = (uint16_t)d; memcpy(rgb + i * 3, rgb + j * 3, 3); }
    };
    // forward pass: neighbours above and to the left (chamfer 3-4)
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
    // backward pass: neighbours below and to the right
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

void fillBlackBackground(uint8_t* rgb, uint32_t w, uint32_t h) {
    const size_t n = (size_t)w * h;
    std::vector<uint8_t> mask(n);
    size_t count = 0;
    for (size_t i = 0; i < n; i++) { uint8_t m = (rgb[i * 3] == 0 && rgb[i * 3 + 1] == 0 && rgb[i * 3 + 2] == 0) ? 1 : 0; mask[i] = m; count += m; }
    if (count == 0) return;
    fillMaskedNearest(rgb, w, h, mask);
}

} // namespace cnxt
