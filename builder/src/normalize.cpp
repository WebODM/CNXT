#include "normalize.h"
#include <cmath>
#include <limits>

namespace cnxt {

static bool intRange(PixelType t, double& range) {
    switch (t) {
        case PixelType::U8: range = 255.0; return true;
        case PixelType::U16: case PixelType::I16: range = 65535.0; return true;
        case PixelType::U32: case PixelType::I32: range = 4294967295.0; return true;
        default: return false;
    }
}

NormParams computeNormParams(const std::vector<ImageInfo>& infos, const std::function<bool(size_t, double&, double&)>& floatRange) {
    NormParams p;
    p.skip = false;
    p.min_value = 0.0;
    p.value_range = 0.0;
    for (size_t i = 0; i < infos.size(); i++) {
        const ImageInfo& info = infos[i];
        if (info.type == PixelType::U8) { p.skip = true; break; }   // gltf.py: stop, assume all uint8
        double r;
        if (intRange(info.type, r)) {
            p.min_value = std::min(p.min_value, 0.0);
            p.value_range = std::max(p.value_range, r);
        } else {
            double mn = 0, mx = 0;
            if (floatRange && floatRange(i, mn, mx)) {
                p.min_value = std::min(p.min_value, mn);
                p.value_range = std::max(p.value_range, mx - p.min_value);
            }
        }
    }
    if (p.value_range == 0.0) p.value_range = 255.0;
    return p;
}

void imageRange(const Image& img, double& mn, double& mx) {
    mn = std::numeric_limits<double>::infinity();
    mx = -std::numeric_limits<double>::infinity();
    size_t n = (size_t)img.w * img.h * img.channels;
    if (img.type == PixelType::F32) {
        const float* p = (const float*)img.data.data();
        for (size_t i = 0; i < n; i++) { float v = p[i]; if (std::isfinite(v)) { if (v < mn) mn = v; if (v > mx) mx = v; } }
    } else if (img.type == PixelType::F64) {
        const double* p = (const double*)img.data.data();
        for (size_t i = 0; i < n; i++) { double v = p[i]; if (std::isfinite(v)) { if (v < mn) mn = v; if (v > mx) mx = v; } }
    } else { mn = 0; mx = 0; }
    if (!std::isfinite(mn)) { mn = 0; mx = 0; }
}

template <typename T>
static void scaleTo8(const T* src, size_t npix, uint32_t channels, double minv, double scale, std::vector<uint8_t>& rgb) {
    uint32_t cc = channels >= 3 ? 3 : 1;
    for (size_t i = 0; i < npix; i++) {
        for (uint32_t c = 0; c < 3; c++) {
            double v = (double)src[i * channels + (cc == 3 ? c : 0)];
            if (!std::isfinite(v)) v = 0;
            v = (v - minv) * scale;
            v = std::nearbyint(v);          // np.around: round half to even
            if (v > 255) v = 255;
            if (v < 0) v = 0;
            rgb[i * 3 + c] = (uint8_t)v;
        }
    }
}

void convertToRGB8(const Image& in, const NormParams& p, std::vector<uint8_t>& rgb) {
    size_t npix = (size_t)in.w * in.h;
    rgb.resize(npix * 3);
    if (in.type == PixelType::U8) {
        const uint8_t* s = in.data.data();
        if (in.channels >= 3) for (size_t i = 0; i < npix; i++) { rgb[i * 3] = s[i * in.channels]; rgb[i * 3 + 1] = s[i * in.channels + 1]; rgb[i * 3 + 2] = s[i * in.channels + 2]; }
        else for (size_t i = 0; i < npix; i++) { uint8_t g = s[i * in.channels]; rgb[i * 3] = g; rgb[i * 3 + 1] = g; rgb[i * 3 + 2] = g; }
        return;
    }
    double minv = p.min_value, range = p.value_range;
    if (p.skip) {
        // gltf.py would feed non-uint8 data straight into a uint8 JPEG writer; use a sane full-range fallback instead.
        if (!intRange(in.type, range)) { double mn, mx; imageRange(in, mn, mx); minv = mn; range = mx - mn; }
        else minv = 0;
        if (range <= 0) range = 1;
    }
    double scale = 255.0 / range;
    switch (in.type) {
        case PixelType::U16: scaleTo8((const uint16_t*)in.data.data(), npix, in.channels, minv, scale, rgb); break;
        case PixelType::I16: scaleTo8((const int16_t*)in.data.data(), npix, in.channels, minv, scale, rgb); break;
        case PixelType::U32: scaleTo8((const uint32_t*)in.data.data(), npix, in.channels, minv, scale, rgb); break;
        case PixelType::I32: scaleTo8((const int32_t*)in.data.data(), npix, in.channels, minv, scale, rgb); break;
        case PixelType::F32: scaleTo8((const float*)in.data.data(), npix, in.channels, minv, scale, rgb); break;
        case PixelType::F64: scaleTo8((const double*)in.data.data(), npix, in.channels, minv, scale, rgb); break;
        default: break;
    }
}

} // namespace cnxt
