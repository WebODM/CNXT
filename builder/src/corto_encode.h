#pragma once
#include "nxt_format.h"
#include <cstdint>
#include <vector>

namespace cnxt {

struct CortoParams {
    float coord_step = 0;      // world-space quantization step (global for the whole file)
    int normal_bits = 10;
    float uv_step = 1.0f / 8192.0f;
    int color_bits[4] = {6, 6, 6, 5};
};

// Compresses a raw node payload (see serializeNode) exactly as Nexus' Extractor::compress does.
// `patchEnds` = triangle_offset of each patch (corto groups). Returns false on failure.
bool cortoEncodeNode(const uint8_t* payload, uint32_t nvert, uint32_t nface, const std::vector<uint32_t>& patchEnds,
                     const nxt::Signature& sig, const CortoParams& p, std::vector<uint8_t>& out);

} // namespace cnxt
