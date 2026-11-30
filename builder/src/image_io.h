#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace cnxt {

enum class PixelType : uint8_t { U8, U16, I16, U32, I32, F32, F64 };
inline size_t pixelTypeSize(PixelType t) {
    switch (t) { case PixelType::U8: return 1; case PixelType::U16: case PixelType::I16: return 2;
                 case PixelType::U32: case PixelType::I32: case PixelType::F32: return 4; default: return 8; }
}

struct ImageInfo {
    uint32_t w = 0, h = 0, channels = 0;
    PixelType type = PixelType::U8;
};

// Interleaved samples, row-major, top-down.
struct Image {
    uint32_t w = 0, h = 0, channels = 0;
    PixelType type = PixelType::U8;
    std::vector<uint8_t> data;
};

bool probeImage(const std::string& path, ImageInfo& info, std::string& err);
bool probeImageMemory(const uint8_t* data, size_t size, ImageInfo& info, std::string& err, const std::string& name);
bool loadImage(const std::string& path, Image& img, std::string& err);
bool loadImageMemory(const uint8_t* data, size_t size, Image& img, std::string& err, const std::string& name);
// TIFF (implemented in tiff_reader.cpp)
bool probeTiff(const uint8_t* data, size_t size, ImageInfo& info, std::string& err);
bool loadTiff(const uint8_t* data, size_t size, Image& img, std::string& err);

} // namespace cnxt
