#pragma once
#include "image_io.h"
#include <functional>
#include <vector>

namespace cnxt {

// Global normalization parameters, computed exactly like ODM's gltf.py convert_materials_to_jpeg().
struct NormParams {
    bool skip = true;          // all-uint8 input (or first material uint8): copy as is
    double min_value = 0.0;
    double value_range = 255.0;
};

// `infos` in material order. `floatRange(i, mn, mx)` must fill the actual min/max of material i's
// samples (only called for floating point images). Mirrors gltf.py including its early break on the
// first uint8 material.
NormParams computeNormParams(const std::vector<ImageInfo>& infos, const std::function<bool(size_t, double&, double&)>& floatRange);

// Computes the min/max over all samples of a float/double image (NaN ignored).
void imageRange(const Image& img, double& mn, double& mx);

// Converts any image to 3-channel 8-bit RGB, top-down. Gray is replicated, alpha dropped,
// non-uint8 data scaled with the gltf.py rule. Images not covered by the rule (mixed inputs
// with `skip`) use a full-range fallback so they never come out garbage.
void convertToRGB8(const Image& in, const NormParams& p, std::vector<uint8_t>& rgb);

} // namespace cnxt
