// Minimal TIFF reader: classic + BigTIFF, strips/tiles, none/PackBits/LZW/Deflate, predictors 1/2/3,
// 8/16/32/64-bit integer and float samples, contiguous or planar, gray/RGB/palette.
#include "image_io.h"
#include "stb_image.h"
#include <cstring>
#include <memory>

namespace cnxt {
namespace {

struct Reader {
    const uint8_t* d;
    size_t n;
    bool be;   // big endian
    bool big;  // BigTIFF

    bool in(size_t off, size_t len) const { return off <= n && len <= n - off; }
    uint16_t u16(size_t off) const { return be ? (uint16_t)((d[off] << 8) | d[off + 1]) : (uint16_t)(d[off] | (d[off + 1] << 8)); }
    uint32_t u32(size_t off) const { return be ? ((uint32_t)d[off] << 24) | ((uint32_t)d[off + 1] << 16) | ((uint32_t)d[off + 2] << 8) | d[off + 3]
                                               : (uint32_t)d[off] | ((uint32_t)d[off + 1] << 8) | ((uint32_t)d[off + 2] << 16) | ((uint32_t)d[off + 3] << 24); }
    uint64_t u64(size_t off) const { return be ? ((uint64_t)u32(off) << 32) | u32(off + 4) : (uint64_t)u32(off) | ((uint64_t)u32(off + 4) << 32); }
};

struct Tag {
    uint16_t id = 0, type = 0;
    uint64_t count = 0;
    size_t valueOff = 0; // offset of the value data (inline or pointed)
};

size_t typeSize(uint16_t t) {
    switch (t) {
        case 1: case 2: case 6: case 7: return 1;
        case 3: case 8: return 2;
        case 4: case 9: case 11: case 13: return 4;
        case 5: case 10: case 12: case 16: case 17: case 18: return 8;
        default: return 0;
    }
}

struct Ifd {
    std::vector<Tag> tags;
    const Tag* find(uint16_t id) const { for (auto& t : tags) if (t.id == id) return &t; return nullptr; }
};

bool readValue(const Reader& r, const Tag& t, uint64_t idx, uint64_t& out) {
    size_t ts = typeSize(t.type);
    if (ts == 0 || idx >= t.count) return false;
    size_t off = t.valueOff + (size_t)idx * ts;
    if (!r.in(off, ts)) return false;
    switch (t.type) {
        case 1: case 7: case 2: out = r.d[off]; return true;
        case 6: out = (uint64_t)(int64_t)(int8_t)r.d[off]; return true;
        case 3: out = r.u16(off); return true;
        case 8: out = (uint64_t)(int64_t)(int16_t)r.u16(off); return true;
        case 4: case 13: out = r.u32(off); return true;
        case 9: out = (uint64_t)(int64_t)(int32_t)r.u32(off); return true;
        case 16: case 17: case 18: out = r.u64(off); return true;
        default: return false;
    }
}

bool parseIfd(const Reader& r, size_t off, Ifd& ifd, std::string& err) {
    size_t entrySize = r.big ? 20 : 12;
    size_t countSize = r.big ? 8 : 2;
    if (!r.in(off, countSize)) { err = "TIFF: IFD out of range"; return false; }
    uint64_t count = r.big ? r.u64(off) : r.u16(off);
    if (count > 65535) { err = "TIFF: absurd IFD entry count"; return false; }
    off += countSize;
    if (!r.in(off, (size_t)count * entrySize)) { err = "TIFF: IFD entries out of range"; return false; }
    for (uint64_t i = 0; i < count; i++, off += entrySize) {
        Tag t;
        t.id = r.u16(off);
        t.type = r.u16(off + 2);
        t.count = r.big ? r.u64(off + 4) : r.u32(off + 4);
        size_t ts = typeSize(t.type);
        if (ts == 0) continue;
        uint64_t bytes = t.count * ts;
        size_t inlineSize = r.big ? 8 : 4;
        size_t valField = off + (r.big ? 12 : 8);
        if (bytes <= inlineSize) t.valueOff = valField;
        else t.valueOff = (size_t)(r.big ? r.u64(valField) : r.u32(valField));
        if (!r.in(t.valueOff, (size_t)bytes)) { err = "TIFF: tag data out of range"; return false; }
        ifd.tags.push_back(t);
    }
    return true;
}

uint64_t tagScalar(const Reader& r, const Ifd& ifd, uint16_t id, uint64_t def) {
    const Tag* t = ifd.find(id);
    uint64_t v;
    if (t && readValue(r, *t, 0, v)) return v;
    return def;
}

bool header(const uint8_t* data, size_t size, Reader& r, size_t& firstIfd, std::string& err) {
    if (size < 8) { err = "TIFF: file too small"; return false; }
    r.d = data; r.n = size;
    if (data[0] == 'I' && data[1] == 'I') r.be = false;
    else if (data[0] == 'M' && data[1] == 'M') r.be = true;
    else { err = "TIFF: bad byte order mark"; return false; }
    uint16_t magic = r.u16(2);
    if (magic == 42) { r.big = false; firstIfd = r.u32(4); }
    else if (magic == 43) {
        if (size < 16 || r.u16(4) != 8) { err = "TIFF: unsupported BigTIFF header"; return false; }
        r.big = true; firstIfd = (size_t)r.u64(8);
    } else { err = "TIFF: bad magic"; return false; }
    return true;
}

struct Layout {
    uint32_t w = 0, h = 0, spp = 1, bps = 8, sampleFormat = 1, compression = 1, photometric = 1, planar = 1, predictor = 1;
    bool tiled = false;
    uint32_t tw = 0, th = 0, rowsPerStrip = 0;
    const Tag* offsets = nullptr;
    const Tag* counts = nullptr;
    const Tag* colormap = nullptr;
};

bool readLayout(const Reader& r, const Ifd& ifd, Layout& L, std::string& err) {
    L.w = (uint32_t)tagScalar(r, ifd, 256, 0);
    L.h = (uint32_t)tagScalar(r, ifd, 257, 0);
    L.spp = (uint32_t)tagScalar(r, ifd, 277, 1);
    L.bps = (uint32_t)tagScalar(r, ifd, 258, 8);
    L.sampleFormat = (uint32_t)tagScalar(r, ifd, 339, 1);
    L.compression = (uint32_t)tagScalar(r, ifd, 259, 1);
    L.photometric = (uint32_t)tagScalar(r, ifd, 262, 1);
    L.planar = (uint32_t)tagScalar(r, ifd, 284, 1);
    L.predictor = (uint32_t)tagScalar(r, ifd, 317, 1);
    L.colormap = ifd.find(320);
    if (L.w == 0 || L.h == 0) { err = "TIFF: missing dimensions"; return false; }
    if (L.w > 65536 || L.h > 65536) { err = "TIFF: image too large"; return false; }
    if (L.spp < 1 || L.spp > 16) { err = "TIFF: unsupported samples per pixel"; return false; }
    // all samples must share bit depth
    const Tag* bpsTag = ifd.find(258);
    if (bpsTag) for (uint64_t i = 1; i < bpsTag->count && i < L.spp; i++) { uint64_t v; if (readValue(r, *bpsTag, i, v) && v != L.bps) { err = "TIFF: mixed bits per sample unsupported"; return false; } }
    if (ifd.find(324)) {
        L.tiled = true;
        L.tw = (uint32_t)tagScalar(r, ifd, 322, 0);
        L.th = (uint32_t)tagScalar(r, ifd, 323, 0);
        L.offsets = ifd.find(324);
        L.counts = ifd.find(325);
        if (L.tw == 0 || L.th == 0) { err = "TIFF: bad tile size"; return false; }
    } else {
        L.offsets = ifd.find(273);
        L.counts = ifd.find(279);
        L.rowsPerStrip = (uint32_t)tagScalar(r, ifd, 278, L.h);
        if (L.rowsPerStrip == 0 || L.rowsPerStrip > L.h) L.rowsPerStrip = L.h;
    }
    if (!L.offsets) { err = "TIFF: no strip/tile offsets"; return false; }
    if (L.compression != 1 && L.compression != 5 && L.compression != 8 && L.compression != 32946 && L.compression != 32773) {
        err = "TIFF: unsupported compression " + std::to_string(L.compression) + " (supported: none, LZW, Deflate, PackBits)";
        return false;
    }
    if (L.photometric == 5 || L.photometric == 6 || L.photometric == 8) { err = "TIFF: unsupported photometric interpretation " + std::to_string(L.photometric); return false; }
    if (L.photometric == 3 && !L.colormap) { err = "TIFF: palette image without colormap"; return false; }
    if (L.sampleFormat == 3) {
        if (L.bps != 32 && L.bps != 64) { err = "TIFF: unsupported float bit depth"; return false; }
    } else if (L.sampleFormat == 1 || L.sampleFormat == 2 || L.sampleFormat == 4) {
        if (L.bps != 8 && L.bps != 16 && L.bps != 32) { err = "TIFF: unsupported bit depth " + std::to_string(L.bps); return false; }
    } else { err = "TIFF: unsupported sample format"; return false; }
    if (L.planar != 1 && L.planar != 2) { err = "TIFF: bad planar configuration"; return false; }
    return true;
}

PixelType layoutType(const Layout& L) {
    if (L.sampleFormat == 3) return L.bps == 32 ? PixelType::F32 : PixelType::F64;
    bool sgn = L.sampleFormat == 2;
    if (L.bps == 8) return PixelType::U8;
    if (L.bps == 16) return sgn ? PixelType::I16 : PixelType::U16;
    return sgn ? PixelType::I32 : PixelType::U32;
}

// ---- decompressors: all write exactly `outSize` bytes or fail.

bool packbits(const uint8_t* in, size_t n, uint8_t* out, size_t outSize) {
    size_t i = 0, o = 0;
    while (o < outSize) {
        if (i >= n) return false;
        int8_t c = (int8_t)in[i++];
        if (c >= 0) {
            size_t len = (size_t)c + 1;
            if (i + len > n || o + len > outSize) return false;
            memcpy(out + o, in + i, len); i += len; o += len;
        } else if (c != -128) {
            size_t len = (size_t)(-c) + 1;
            if (i >= n || o + len > outSize) return false;
            memset(out + o, in[i++], len); o += len;
        }
    }
    return true;
}

bool lzw(const uint8_t* in, size_t n, uint8_t* out, size_t outSize) {
    // TIFF 6 LZW (MSB-first codes, early change). Table entries reference (prefix, suffix) chains.
    std::vector<uint32_t> prefix(4096);
    std::vector<uint8_t> suffix(4096);
    std::vector<uint16_t> lengths(4096);
    for (int i = 0; i < 256; i++) { prefix[i] = 0xffffffff; suffix[i] = (uint8_t)i; lengths[i] = 1; }
    uint32_t next = 258;
    int width = 9;
    uint64_t bitbuf = 0;
    int bits = 0;
    size_t i = 0, o = 0;
    uint32_t prev = 0xffffffff;
    std::vector<uint8_t> tmp;
    tmp.reserve(4096);
    auto emit = [&](uint32_t code) -> bool {
        uint16_t len = lengths[code];
        if (o + len > outSize) { // allow a final partial write? No: TIFF strips are exact
            return false;
        }
        size_t pos = o + len;
        uint32_t c = code;
        while (c != 0xffffffff) { out[--pos] = suffix[c]; c = prefix[c]; }
        o += len;
        return true;
    };
    auto firstByte = [&](uint32_t code) -> uint8_t {
        uint32_t c = code;
        while (prefix[c] != 0xffffffff) c = prefix[c];
        return suffix[c];
    };
    while (o < outSize) {
        while (bits < width) {
            if (i >= n) return o == outSize;
            bitbuf = (bitbuf << 8) | in[i++];
            bits += 8;
        }
        uint32_t code = (uint32_t)((bitbuf >> (bits - width)) & ((1u << width) - 1));
        bits -= width;
        if (code == 257) break;                    // EOI
        if (code == 256) { next = 258; width = 9; prev = 0xffffffff; continue; }
        if (prev == 0xffffffff) {
            if (code > 255) return false;
            if (!emit(code)) return false;
            prev = code;
            continue;
        }
        if (code < next) {
            if (!emit(code)) return false;
            if (next < 4096) { prefix[next] = prev; suffix[next] = firstByte(code); lengths[next] = (uint16_t)(lengths[prev] + 1); next++; }
        } else if (code == next && next < 4096) {
            prefix[next] = prev; suffix[next] = firstByte(prev); lengths[next] = (uint16_t)(lengths[prev] + 1); next++;
            if (!emit(code)) return false;
        } else return false;
        prev = code;
        if (next + 1 >= (1u << width) && width < 12) width++;  // early change
    }
    return o == outSize;
}

bool inflate(const uint8_t* in, size_t n, uint8_t* out, size_t outSize) {
    if (n > 0x7fffffff || outSize > 0x7fffffff) return false;
    int len = stbi_zlib_decode_buffer((char*)out, (int)outSize, (const char*)in, (int)n);
    return len == (int)outSize;
}

void undoPredictor(const Layout& L, uint8_t* row, uint32_t width, uint32_t spp, size_t bytesPerSample) {
    if (L.predictor == 2) {
        size_t stride = spp;
        if (bytesPerSample == 1) { for (size_t x = stride; x < (size_t)width * spp; x++) row[x] = (uint8_t)(row[x] + row[x - stride]); }
        else if (bytesPerSample == 2) { uint16_t* r = (uint16_t*)row; for (size_t x = stride; x < (size_t)width * spp; x++) r[x] = (uint16_t)(r[x] + r[x - stride]); }
        else if (bytesPerSample == 4) { uint32_t* r = (uint32_t*)row; for (size_t x = stride; x < (size_t)width * spp; x++) r[x] = r[x] + r[x - stride]; }
    } else if (L.predictor == 3) {
        // floating point predictor (libtiff fpAcc): bytes are stored planar-by-byte (MSB plane first),
        // horizontally differenced with stride = samples per pixel; result is assembled native-endian.
        size_t nbytes = (size_t)width * spp * bytesPerSample;
        size_t stride = spp;
        for (size_t x = stride; x < nbytes; x++) row[x] = (uint8_t)(row[x] + row[x - stride]);
        std::vector<uint8_t> tmp(row, row + nbytes);
        size_t samples = (size_t)width * spp;
        for (size_t s = 0; s < samples; s++)
            for (size_t b = 0; b < bytesPerSample; b++)
                row[s * bytesPerSample + b] = tmp[(bytesPerSample - 1 - b) * samples + s];  // big-endian byte planes -> little-endian
    }
}

} // namespace

bool probeTiff(const uint8_t* data, size_t size, ImageInfo& info, std::string& err) {
    Reader r; size_t ifdOff;
    if (!header(data, size, r, ifdOff, err)) return false;
    Ifd ifd;
    if (!parseIfd(r, ifdOff, ifd, err)) return false;
    Layout L;
    if (!readLayout(r, ifd, L, err)) return false;
    info.w = L.w; info.h = L.h;
    info.channels = L.photometric == 3 ? 3 : L.spp;
    info.type = L.photometric == 3 ? PixelType::U8 : layoutType(L);
    if (L.photometric == 3 && L.bps == 16) info.type = PixelType::U16;
    return true;
}

bool loadTiff(const uint8_t* data, size_t size, Image& img, std::string& err) {
    Reader r; size_t ifdOff;
    if (!header(data, size, r, ifdOff, err)) return false;
    Ifd ifd;
    if (!parseIfd(r, ifdOff, ifd, err)) return false;
    Layout L;
    if (!readLayout(r, ifd, L, err)) return false;

    size_t bps = L.bps / 8;
    PixelType type = layoutType(L);
    uint32_t planes = L.planar == 2 ? L.spp : 1;
    uint32_t sppPerPlane = L.planar == 2 ? 1 : L.spp;

    std::vector<uint8_t> raw((size_t)L.w * L.h * L.spp * bps);
    uint32_t tw = L.tiled ? L.tw : L.w;
    uint32_t th = L.tiled ? L.th : L.rowsPerStrip;
    uint32_t tilesX = (L.w + tw - 1) / tw;
    uint32_t tilesY = (L.h + th - 1) / th;
    uint64_t perPlane = (uint64_t)tilesX * tilesY;
    if (L.offsets->count < perPlane * planes) { err = "TIFF: too few strip/tile offsets"; return false; }
    size_t chunkBytes = (size_t)tw * th * sppPerPlane * bps;
    std::vector<uint8_t> chunk(chunkBytes);
    bool swap = r.be && bps > 1 && L.predictor != 3;   // predictor 3 output is already native-endian

    for (uint32_t plane = 0; plane < planes; plane++) {
        for (uint32_t ty = 0; ty < tilesY; ty++) {
            for (uint32_t tx = 0; tx < tilesX; tx++) {
                uint64_t idx = plane * perPlane + (uint64_t)ty * tilesX + tx;
                uint64_t off, cnt = 0;
                if (!readValue(r, *L.offsets, idx, off)) { err = "TIFF: bad chunk offset"; return false; }
                if (L.counts) readValue(r, *L.counts, idx, cnt);
                uint32_t rows = L.tiled ? th : std::min(th, L.h - ty * th);
                size_t need = L.tiled ? chunkBytes : (size_t)tw * rows * sppPerPlane * bps;
                if (L.compression == 1) {
                    if (cnt == 0) cnt = need;
                    if (!r.in((size_t)off, (size_t)std::min<uint64_t>(cnt, need))) { err = "TIFF: chunk data out of range"; return false; }
                    if (cnt < need) { err = "TIFF: truncated strip"; return false; }
                    memcpy(chunk.data(), data + off, need);
                } else {
                    if (cnt == 0 || !r.in((size_t)off, (size_t)cnt)) { err = "TIFF: chunk data out of range"; return false; }
                    bool ok;
                    if (L.compression == 5) ok = lzw(data + off, (size_t)cnt, chunk.data(), need);
                    else if (L.compression == 32773) ok = packbits(data + off, (size_t)cnt, chunk.data(), need);
                    else ok = inflate(data + off, (size_t)cnt, chunk.data(), need);
                    if (!ok) { err = "TIFF: corrupt compressed data in chunk " + std::to_string(idx); return false; }
                }
                // rows of this chunk -> raw
                size_t rowBytesChunk = (size_t)tw * sppPerPlane * bps;
                for (uint32_t y = 0; y < rows; y++) {
                    uint8_t* row = chunk.data() + (size_t)y * rowBytesChunk;
                    if (swap) {
                        size_t ns = (size_t)tw * sppPerPlane;
                        if (bps == 2) for (size_t s = 0; s < ns; s++) std::swap(row[s * 2], row[s * 2 + 1]);
                        else if (bps == 4) for (size_t s = 0; s < ns; s++) { std::swap(row[s * 4], row[s * 4 + 3]); std::swap(row[s * 4 + 1], row[s * 4 + 2]); }
                        else if (bps == 8) for (size_t s = 0; s < ns; s++) for (int b = 0; b < 4; b++) std::swap(row[s * 8 + b], row[s * 8 + 7 - b]);
                    }
                    if (L.predictor == 2 || L.predictor == 3) undoPredictor(L, row, tw, sppPerPlane, bps);
                    uint32_t yy = ty * th + y;
                    if (yy >= L.h) break;
                    uint32_t x0 = tx * tw;
                    uint32_t cols = std::min(tw, L.w - x0);
                    if (planes == 1) {
                        memcpy(raw.data() + ((size_t)yy * L.w + x0) * L.spp * bps, row, (size_t)cols * L.spp * bps);
                    } else {
                        for (uint32_t x = 0; x < cols; x++)
                            memcpy(raw.data() + (((size_t)yy * L.w + x0 + x) * L.spp + plane) * bps, row + (size_t)x * bps, bps);
                    }
                }
            }
        }
    }

    if (L.photometric == 3) {
        // palette -> RGB (colormap is 3 * 2^bps uint16 entries, 16-bit each)
        size_t entries = (size_t)1 << L.bps;
        if (L.colormap->count < entries * 3) { err = "TIFF: short colormap"; return false; }
        img.w = L.w; img.h = L.h; img.channels = 3; img.type = PixelType::U8;
        img.data.resize((size_t)L.w * L.h * 3);
        for (size_t i = 0; i < (size_t)L.w * L.h; i++) {
            uint32_t v = bps == 1 ? raw[i] : ((uint16_t*)raw.data())[i];
            if (v >= entries) v = (uint32_t)entries - 1;
            for (int c = 0; c < 3; c++) { uint64_t cv; readValue(r, *L.colormap, c * entries + v, cv); img.data[i * 3 + c] = (uint8_t)(cv >> 8); }
        }
        return true;
    }
    if (L.photometric == 0) {
        // WhiteIsZero: invert integer samples
        size_t ns = (size_t)L.w * L.h * L.spp;
        if (bps == 1) for (size_t i = 0; i < ns; i++) raw[i] = (uint8_t)~raw[i];
        else if (bps == 2 && L.sampleFormat == 1) { uint16_t* p = (uint16_t*)raw.data(); for (size_t i = 0; i < ns; i++) p[i] = (uint16_t)~p[i]; }
    }
    img.w = L.w; img.h = L.h; img.channels = L.spp; img.type = type;
    img.data.swap(raw);
    return true;
}

} // namespace cnxt
