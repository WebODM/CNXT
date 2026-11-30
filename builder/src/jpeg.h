// Baseline JPEG in the DCT domain: parsing, Huffman transcoding of 4:2:0 sources into a store of
// per-block entropy-coded bits (standard tables), DCT-domain half-scale decode, and encoding of
// YCbCr 4:2:0 planes.
#pragma once
#include "bigalloc.h"
#include <algorithm>
#include <cstdint>
#include <string>
#include <vector>

namespace cnxt {
namespace jpeg {

extern const uint8_t kZigzag[64];   // zigzag position -> natural (row-major) index

struct Huff {
    uint8_t counts[17] = {0};   // counts[1..16]
    uint8_t symbols[256] = {0};
    int nsym = 0;
};

struct Info {
    uint32_t w = 0, h = 0;
    bool fast = false;            // baseline/extended Huffman, 8-bit, 3 components, single scan, 4:2:0
    std::string why;              // reason when !fast
    uint16_t quant[3][64];        // per component, natural order
    Huff dc[3], ac[3];            // per component
    uint32_t restart = 0;
    const uint8_t* scan = nullptr;
    size_t scanSize = 0;
};

bool parse(const uint8_t* data, size_t size, Info& info);

// libjpeg standard quantization tables scaled to `quality`, natural order: [0] luma, [1] chroma.
void qualityTables(int quality, uint16_t out[2][64]);

// Planes of a YCbCr 4:2:0 image: Y is w*h, Cb/Cr are ceil(w/2)*ceil(h/2), row-major, tight.
struct Planes {
    uint32_t w = 0, h = 0;
    Bytes y, cb, cr;
    uint32_t cw() const { return (w + 1) / 2; }
    uint32_t ch() const { return (h + 1) / 2; }
    void resize(uint32_t W, uint32_t H) { w = W; h = H; y.resize((size_t)W * H); cb.resize((size_t)cw() * ch()); cr.resize(cb.size()); }
    void clear() { w = h = 0; Bytes().swap(y); Bytes().swap(cb); Bytes().swap(cr); }
};

// One 16x16 MCU of the store: AC bits of its 6 blocks (Y0 Y1 Y2 Y3 Cb Cr) coded with the standard
// tables and the output quantization, back to back from `start`; absolute DC per block.
struct Mcu {
    uint32_t start;
    uint16_t len[6];
    int16_t dc[6];
};

struct Coded {
    uint32_t mcusX = 0, mcusY = 0;
    Bytes bits;
    BigVec<Mcu> mcus;
    void clear() { mcusX = mcusY = 0; Bytes().swap(bits); BigVec<Mcu>().swap(mcus); }
};

// Decodes a fast-path source once: re-codes every MCU into `out` for the output quantization
// tables `q` (natural order, [0] luma [1] chroma) and, when `half` is set, writes the half-size
// image (scaled 4x4 IDCT) into it, sized ceil(w/2) x ceil(h/2).
bool transcode(const Info& info, const uint16_t q[2][64], Coded& out, Planes* half, std::string& err);

// Big-endian bit writer (no byte stuffing; Writer::finish stuffs). Valid bits sit at the top of
// `acc`; every put stores 8 bytes and keeps < 8 pending bits, so the buffer needs 8 bytes of slack.
struct BitWriter {
    Bytes buf;
    size_t pos = 0;
    uint64_t acc = 0;
    int n = 0;
    // len in [1, 56]
    inline void put(uint64_t code, int len) {
        acc |= code << (64 - n - len);
        n += len;
        uint64_t v = __builtin_bswap64(acc);
        __builtin_memcpy(buf.data() + pos, &v, 8);
        pos += n >> 3;
        acc <<= n & ~7;
        n &= 7;
    }
    inline void reserve(size_t bytes) {
        if (pos + bytes + 16 > buf.size()) buf.resize(std::max(buf.size() * 2, pos + bytes + 4096));
    }
    uint64_t bitPos() const { return (uint64_t)pos * 8 + n; }
    void flush(bool ones);
};

// Encoder for one output image: header, MCUs, trailer. Standard Huffman tables.
class Writer {
public:
    void begin(uint32_t w, uint32_t h, const uint16_t q[2][64]);
    // Appends `count` consecutive MCUs from the store (AC bits copied, DC re-predicted).
    void copyMcus(const Coded& src, const Mcu* m, size_t count);
    // Appends one MCU of flat blocks.
    void flatMcu(int16_t y, int16_t cb, int16_t cr);
    // Appends one MCU from quantized coefficient blocks (natural order), 6 blocks.
    void codedMcu(const int16_t blocks[6][64]);
    void finish(std::vector<uint8_t>& out);
private:
    void dc(int comp, int v);
    BitWriter w_;
    int pred_[3] = {0, 0, 0};
    std::vector<uint8_t> header_;
};

// Encodes YCbCr 4:2:0 planes (w, h as given; edges replicated to whole MCUs).
void encodePlanes(const Planes& p, int quality, std::vector<uint8_t>& out);

// Reciprocals of a quantization table (natural order), for fdctQuant.
void reciprocals(const uint16_t* q, float* out);
// Forward DCT + quantization (recip = 1/q) of an 8x8 block of samples (stride in bytes), natural order.
void fdctQuant(const uint8_t* src, size_t stride, const float* recip, int16_t* out);
// Inverse: dequantize the store's coded MCU back to pixels (16x16 Y, 8x8 Cb/Cr).
void decodeMcu(const Coded& src, const Mcu& m, const uint16_t q[2][64], uint8_t y[256], uint8_t cb[64], uint8_t cr[64]);

} // namespace jpeg
} // namespace cnxt
