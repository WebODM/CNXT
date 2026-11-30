#include "corto_encode.h"
#include "corto/encoder.h"
#include <cstring>

namespace cnxt {

bool cortoEncodeNode(const uint8_t* payload, uint32_t nvert, uint32_t nface, const std::vector<uint32_t>& patchEnds,
                     const nxt::Signature& sig, const CortoParams& p, std::vector<uint8_t>& out) {
    if (nvert == 0) return false;
    const uint8_t* q = payload;
    const float* coords = (const float*)q; q += (size_t)nvert * 12;
    const float* uvs = nullptr;
    if (sig.hasTextures()) { uvs = (const float*)q; q += (size_t)nvert * 8; }
    const int16_t* normals = nullptr;
    if (sig.hasNormals()) { normals = (const int16_t*)q; q += (size_t)nvert * 6; }
    const uint8_t* colors = nullptr;
    if (sig.hasColors()) { colors = q; q += (size_t)nvert * 4; }
    const uint16_t* faces = sig.hasIndex() ? (const uint16_t*)q : nullptr;

    // corto keeps pointers to the input arrays; copy unaligned data into aligned buffers first.
    std::vector<float> coordsA(coords, coords + (size_t)nvert * 3);
    std::vector<float> uvA; if (uvs) uvA.assign(uvs, uvs + (size_t)nvert * 2);
    std::vector<int16_t> nA; if (normals) { nA.resize((size_t)nvert * 3); memcpy(nA.data(), normals, nA.size() * 2); }
    std::vector<uint16_t> fA; if (faces) fA.assign(faces, faces + (size_t)nface * 3);

    crt::Encoder encoder(nvert, nface);
    for (uint32_t e : patchEnds) encoder.addGroup((int)e);
    if (nface == 0) encoder.addPositions(coordsA.data(), p.coord_step);
    else encoder.addPositions(coordsA.data(), fA.data(), p.coord_step);
    if (normals) encoder.addNormals(nA.data(), p.normal_bits, nface == 0 ? crt::NormalAttr::DIFF : crt::NormalAttr::ESTIMATED);
    if (colors) encoder.addColors(colors, p.color_bits[0], p.color_bits[1], p.color_bits[2], p.color_bits[3]);
    if (uvs) encoder.addUvs(uvA.data(), p.uv_step);
    encoder.encode();
    out.assign(encoder.stream.data(), encoder.stream.data() + encoder.stream.size());
    return !out.empty();
}

} // namespace cnxt
