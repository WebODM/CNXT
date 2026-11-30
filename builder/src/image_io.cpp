#include "image_io.h"
#include "platform.h"
#include "stb_image.h"
#include <cstring>

namespace cnxt {

static bool looksLikeTiff(const uint8_t* d, size_t n) {
    return n >= 4 && ((d[0] == 'I' && d[1] == 'I' && d[2] == 42 && d[3] == 0) || (d[0] == 'M' && d[1] == 'M' && d[2] == 0 && d[3] == 42) ||
                      (d[0] == 'I' && d[1] == 'I' && d[2] == 43 && d[3] == 0) || (d[0] == 'M' && d[1] == 'M' && d[2] == 0 && d[3] == 43));
}

bool probeImageMemory(const uint8_t* data, size_t size, ImageInfo& info, std::string& err, const std::string& name) {
    if (looksLikeTiff(data, size)) return probeTiff(data, size, info, err);
    int w, h, c;
    if (size > 0x7fffffff) { err = "image too large: " + name; return false; }
    if (!stbi_info_from_memory(data, (int)size, &w, &h, &c)) { err = "unsupported image: " + name + " (" + stbi_failure_reason() + ")"; return false; }
    info.w = (uint32_t)w; info.h = (uint32_t)h; info.channels = (uint32_t)c;
    info.type = stbi_is_16_bit_from_memory(data, (int)size) ? PixelType::U16 : PixelType::U8;
    return true;
}

bool probeImage(const std::string& path, ImageInfo& info, std::string& err) {
    MappedFile mf;
    if (!mf.open(path, &err)) return false;
    return probeImageMemory(mf.data(), mf.size(), info, err, path);
}

bool loadImageMemory(const uint8_t* data, size_t size, Image& img, std::string& err, const std::string& name) {
    if (looksLikeTiff(data, size)) return loadTiff(data, size, img, err);
    if (size > 0x7fffffff) { err = "image too large: " + name; return false; }
    int w, h, c;
    if (stbi_is_16_bit_from_memory(data, (int)size)) {
        uint16_t* p = stbi_load_16_from_memory(data, (int)size, &w, &h, &c, 0);
        if (!p) { err = "cannot decode " + name + ": " + stbi_failure_reason(); return false; }
        img.w = w; img.h = h; img.channels = c; img.type = PixelType::U16;
        img.data.assign((uint8_t*)p, (uint8_t*)p + (size_t)w * h * c * 2);
        stbi_image_free(p);
    } else {
        uint8_t* p = stbi_load_from_memory(data, (int)size, &w, &h, &c, 0);
        if (!p) { err = "cannot decode " + name + ": " + stbi_failure_reason(); return false; }
        img.w = w; img.h = h; img.channels = c; img.type = PixelType::U8;
        img.data.assign(p, p + (size_t)w * h * c);
        stbi_image_free(p);
    }
    return true;
}

bool loadImage(const std::string& path, Image& img, std::string& err) {
    MappedFile mf;
    if (!mf.open(path, &err)) return false;
    return loadImageMemory(mf.data(), mf.size(), img, err, path);
}

} // namespace cnxt
