// Nearest-colour fill of masked (background) pixels: two-pass chamfer propagation, O(pixels).
#pragma once
#include <cstdint>
#include <vector>

namespace cnxt {

// rgb: w*h*3. mask: w*h, non-zero = pixel to fill. Filled pixels take the colour of the (approximately)
// nearest unmasked pixel; if everything is masked nothing changes.
void fillMaskedNearest(uint8_t* rgb, uint32_t w, uint32_t h, const std::vector<uint8_t>& mask);

// Convenience: fills every exactly-black (0,0,0) pixel, i.e. the untextured background written by
// mvs-texturing/ODM, so triangles that sample slightly outside their chart (edge slivers, mipmaps,
// cross-seam collapses at coarse levels) get neighbouring colours instead of black.
void fillBlackBackground(uint8_t* rgb, uint32_t w, uint32_t h);

} // namespace cnxt
