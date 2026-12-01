#include "jpeg.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#ifdef __AVX2__
#include <immintrin.h>
#endif

namespace cnxt {
namespace jpeg {

const uint8_t kZigzag[64] = {0, 1, 8, 16, 9, 2, 3, 10, 17, 24, 32, 25, 18, 11, 4, 5, 12, 19, 26, 33, 40, 48, 41, 34, 27, 20, 13, 6, 7, 14, 21, 28,
                             35, 42, 49, 56, 57, 50, 43, 36, 29, 22, 15, 23, 30, 37, 44, 51, 58, 59, 52, 45, 38, 31, 39, 46, 53, 60, 61, 54, 47, 55, 62, 63};

namespace {

constexpr double PI = 3.14159265358979323846;

const uint8_t kDcLumBits[17] = {0, 0, 1, 5, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0};
const uint8_t kDcChromaBits[17] = {0, 0, 3, 1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 0};
const uint8_t kDcVal[12] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11};
const uint8_t kAcLumBits[17] = {0, 0, 2, 1, 3, 3, 2, 4, 3, 5, 5, 4, 4, 0, 0, 1, 0x7d};
const uint8_t kAcLumVal[162] = {
    0x01, 0x02, 0x03, 0x00, 0x04, 0x11, 0x05, 0x12, 0x21, 0x31, 0x41, 0x06, 0x13, 0x51, 0x61, 0x07, 0x22, 0x71, 0x14, 0x32, 0x81, 0x91, 0xa1, 0x08, 0x23, 0x42, 0xb1, 0xc1, 0x15, 0x52, 0xd1, 0xf0,
    0x24, 0x33, 0x62, 0x72, 0x82, 0x09, 0x0a, 0x16, 0x17, 0x18, 0x19, 0x1a, 0x25, 0x26, 0x27, 0x28, 0x29, 0x2a, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3a, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48, 0x49,
    0x4a, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59, 0x5a, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69, 0x6a, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7a, 0x83, 0x84, 0x85, 0x86, 0x87, 0x88, 0x89,
    0x8a, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9a, 0xa2, 0xa3, 0xa4, 0xa5, 0xa6, 0xa7, 0xa8, 0xa9, 0xaa, 0xb2, 0xb3, 0xb4, 0xb5, 0xb6, 0xb7, 0xb8, 0xb9, 0xba, 0xc2, 0xc3, 0xc4, 0xc5,
    0xc6, 0xc7, 0xc8, 0xc9, 0xca, 0xd2, 0xd3, 0xd4, 0xd5, 0xd6, 0xd7, 0xd8, 0xd9, 0xda, 0xe1, 0xe2, 0xe3, 0xe4, 0xe5, 0xe6, 0xe7, 0xe8, 0xe9, 0xea, 0xf1, 0xf2, 0xf3, 0xf4, 0xf5, 0xf6, 0xf7, 0xf8,
    0xf9, 0xfa};
const uint8_t kAcChromaBits[17] = {0, 0, 2, 1, 2, 4, 4, 3, 4, 7, 5, 4, 4, 0, 1, 2, 0x77};
const uint8_t kAcChromaVal[162] = {
    0x00, 0x01, 0x02, 0x03, 0x11, 0x04, 0x05, 0x21, 0x31, 0x06, 0x12, 0x41, 0x51, 0x07, 0x61, 0x71, 0x13, 0x22, 0x32, 0x81, 0x08, 0x14, 0x42, 0x91, 0xa1, 0xb1, 0xc1, 0x09, 0x23, 0x33, 0x52, 0xf0,
    0x15, 0x62, 0x72, 0xd1, 0x0a, 0x16, 0x24, 0x34, 0xe1, 0x25, 0xf1, 0x17, 0x18, 0x19, 0x1a, 0x26, 0x27, 0x28, 0x29, 0x2a, 0x35, 0x36, 0x37, 0x38, 0x39, 0x3a, 0x43, 0x44, 0x45, 0x46, 0x47, 0x48,
    0x49, 0x4a, 0x53, 0x54, 0x55, 0x56, 0x57, 0x58, 0x59, 0x5a, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69, 0x6a, 0x73, 0x74, 0x75, 0x76, 0x77, 0x78, 0x79, 0x7a, 0x82, 0x83, 0x84, 0x85, 0x86, 0x87,
    0x88, 0x89, 0x8a, 0x92, 0x93, 0x94, 0x95, 0x96, 0x97, 0x98, 0x99, 0x9a, 0xa2, 0xa3, 0xa4, 0xa5, 0xa6, 0xa7, 0xa8, 0xa9, 0xaa, 0xb2, 0xb3, 0xb4, 0xb5, 0xb6, 0xb7, 0xb8, 0xb9, 0xba, 0xc2, 0xc3,
    0xc4, 0xc5, 0xc6, 0xc7, 0xc8, 0xc9, 0xca, 0xd2, 0xd3, 0xd4, 0xd5, 0xd6, 0xd7, 0xd8, 0xd9, 0xda, 0xe2, 0xe3, 0xe4, 0xe5, 0xe6, 0xe7, 0xe8, 0xe9, 0xea, 0xf2, 0xf3, 0xf4, 0xf5, 0xf6, 0xf7, 0xf8,
    0xf9, 0xfa};

const uint8_t kLumQuant[64] = {16, 11, 10, 16, 24, 40, 51, 61, 12, 12, 14, 19, 26, 58, 60, 55, 14, 13, 16, 24, 40, 57, 69, 56, 14, 17, 22, 29, 51, 87, 80, 62,
                               18, 22, 37, 56, 68, 109, 103, 77, 24, 35, 55, 64, 81, 104, 113, 92, 49, 64, 78, 87, 103, 121, 120, 101, 72, 92, 95, 98, 112, 100, 103, 99};
const uint8_t kChromaQuant[64] = {17, 18, 24, 47, 99, 99, 99, 99, 18, 21, 26, 66, 99, 99, 99, 99, 24, 26, 56, 99, 99, 99, 99, 99, 47, 66, 99, 99, 99, 99, 99, 99,
                                  99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99, 99};

inline uint64_t loadBe64(const uint8_t* p) {
    uint64_t v;
    memcpy(&v, p, 8);
    return __builtin_bswap64(v);
}
inline int bitCount(int v) {
    unsigned a = (unsigned)(v < 0 ? -v : v);
    return a ? 32 - __builtin_clz(a) : 0;
}

struct Enc {
    uint16_t code[256];
    uint8_t len[256];
    void build(const uint8_t* bits, const uint8_t* vals) {
        memset(len, 0, sizeof(len));
        memset(code, 0, sizeof(code));
        uint32_t c = 0;
        int k = 0;
        for (int l = 1; l <= 16; l++) {
            for (int i = 0; i < bits[l]; i++, k++) { code[vals[k]] = (uint16_t)c++; len[vals[k]] = (uint8_t)l; }
            c <<= 1;
        }
    }
};

struct Dec {
    static constexpr int FAST = 9;
    uint16_t fast[1 << FAST];   // (len << 8) | symbol; 0 when the code is longer than FAST
    uint32_t maxcode[18];       // per length: first code above this length, left-aligned to 16 bits
    int32_t delta[17];
    uint8_t symbols[256];
    bool build(const uint8_t* bits, const uint8_t* vals) {
        memset(fast, 0, sizeof(fast));
        int total = 0;
        for (int l = 1; l <= 16; l++) total += bits[l];
        if (total > 256) return false;
        memcpy(symbols, vals, total);
        uint32_t c = 0;
        int k = 0;
        for (int l = 1; l <= 16; l++) {
            delta[l] = k - (int)c;
            for (int i = 0; i < bits[l]; i++, k++, c++) {
                if (l <= FAST) {
                    uint32_t first = c << (FAST - l), n = 1u << (FAST - l);
                    for (uint32_t j = 0; j < n; j++) fast[first + j] = (uint16_t)((l << 8) | vals[k]);
                }
            }
            if (c > (1u << l)) return false;
            maxcode[l] = c << (16 - l);
            c <<= 1;
        }
        maxcode[17] = 0xffffffffu;
        return true;
    }
};

struct Tables {
    Enc dcEnc[2], acEnc[2];
    Dec dcDec[2], acDec[2];
    Tables() {
        dcEnc[0].build(kDcLumBits, kDcVal); dcEnc[1].build(kDcChromaBits, kDcVal);
        acEnc[0].build(kAcLumBits, kAcLumVal); acEnc[1].build(kAcChromaBits, kAcChromaVal);
        dcDec[0].build(kDcLumBits, kDcVal); dcDec[1].build(kDcChromaBits, kDcVal);
        acDec[0].build(kAcLumBits, kAcLumVal); acDec[1].build(kAcChromaBits, kAcChromaVal);
    }
};
const Tables& tables() {
    static const Tables t;
    return t;
}

// Big-endian bit reader over unstuffed entropy data (padded with >= 8 zero bytes).
struct Reader {
    const uint8_t* p;
    const uint8_t* end;   // last position a refill may load from
    uint64_t buf = 0;
    int n = 0;
    Reader(const uint8_t* data, size_t size) : p(data), end(data + size) {}
    void seek(const uint8_t* q) { p = q; buf = 0; n = 0; }
    inline void refill() {
        if (p > end) p = end;
        buf |= loadBe64(p) >> n;
        p += (63 - n) >> 3;
        n |= 56;
    }
    inline uint32_t peek(int k) const { return (uint32_t)(buf >> (64 - k)); }
    inline void skip(int k) { buf <<= k; n -= k; }
    inline uint32_t bits(int k) { uint32_t v = (uint32_t)(buf >> (64 - k)); buf <<= k; n -= k; return v; }
    // -1 on an invalid code. Needs >= 16 bits buffered.
    inline int decode(const Dec& d) {
        uint32_t e = d.fast[buf >> (64 - Dec::FAST)];
        if (e) { skip((int)(e >> 8)); return (int)(e & 255); }
        uint32_t c = (uint32_t)(buf >> 48);
        int l = Dec::FAST + 1;
        while (c >= d.maxcode[l]) l++;
        if (l > 16) return -1;
        int s = d.symbols[(int)(c >> (16 - l)) + d.delta[l]];
        skip(l);
        return s;
    }
};

inline int extend(uint32_t v, int s) { return (int)v - (int)(((v >> (s - 1)) ^ 1) & 1) * ((1 << s) - 1); }

// Register-resident bit writer for hot loops (never passed by reference, so the compiler keeps it
// out of memory despite the byte stores); same layout rules as BitWriter.
struct Sink {
    uint8_t* p;
    uint64_t acc;
    int n;
    inline void put(uint64_t code, int len) {
        acc |= code << (64 - n - len);
        n += len;
        uint64_t v = __builtin_bswap64(acc);
        memcpy(p, &v, 8);
        p += n >> 3;
        acc <<= n & ~7;
        n &= 7;
    }
};

// zigzag position -> index into the low 4x4 corner (row*4+col), or -1
struct Low4 {
    int8_t idx[64];
    Low4() {
        for (int k = 0; k < 64; k++) {
            int nat = kZigzag[k], r = nat >> 3, c = nat & 7;
            idx[k] = (r < 4 && c < 4) ? (int8_t)(r * 4 + c) : (int8_t)-1;
        }
    }
};
const Low4 kLow4;

// Scaled 4x4 IDCT matrix: f = M F M^T on the low 4x4 coefficients of an 8x8 block.
struct Idct4 {
    float m[4][4];
    Idct4() {
        for (int i = 0; i < 4; i++)
            for (int u = 0; u < 4; u++) m[i][u] = (float)((u == 0 ? std::sqrt(0.5) : 1.0) * 0.5 * std::cos((2 * i + 1) * u * PI / 8));
    }
};
const Idct4 kIdct4;

// 8x8 DCT basis: c[u][x] = C(u)/2 cos((2x+1)u pi/16)
struct Dct8 {
    alignas(32) float c[8][8];
    alignas(32) float ct[8][8];
    Dct8() {
        for (int u = 0; u < 8; u++)
            for (int x = 0; x < 8; x++) { c[u][x] = (float)((u == 0 ? std::sqrt(0.5) : 1.0) * 0.5 * std::cos((2 * x + 1) * u * PI / 16)); ct[x][u] = c[u][x]; }
    }
};
const Dct8 kDct;

inline uint8_t clamp8(float v) {
    int i = (int)std::lrintf(v);
    return (uint8_t)(i < 0 ? 0 : (i > 255 ? 255 : i));
}

// Decodes one block's AC symbols (k = 1..63) into zigzag-indexed values; false on corrupt data.
inline bool decodeAc(Reader& r, const Dec& ac, int16_t* zz) {
    for (int k = 1; k < 64;) {
        if (r.n < 32) r.refill();
        int rs = r.decode(ac);
        if (rs < 0) return false;
        int run = rs >> 4, s = rs & 15;
        if (s == 0) {
            if (run != 15) return true;
            k += 16;
            continue;
        }
        k += run;
        if (k > 63) return false;
        zz[k++] = (int16_t)extend(r.bits(s), s);
    }
    return true;
}

// Codes AC values (zigzag order) with the standard table into `w`.
inline void encodeAc(BitWriter& w, const Enc& ac, const int16_t* zz) {
    int run = 0;
    for (int k = 1; k < 64; k++) {
        int v = zz[k];
        if (!v) { run++; continue; }
        while (run >= 16) { w.put(ac.code[0xf0], ac.len[0xf0]); run -= 16; }
        int s = bitCount(v);
        uint32_t raw = (uint32_t)(v < 0 ? v - 1 : v) & ((1u << s) - 1);
        int rs = (run << 4) | s;
        w.put(((uint32_t)ac.code[rs] << s) | raw, ac.len[rs] + s);
        run = 0;
    }
    if (run) w.put(ac.code[0], ac.len[0]);
}

constexpr size_t SLACK = 8192;   // zero bytes after unstuffed data: more than one MCU can consume

void unstuff(const uint8_t* d, size_t n, Bytes& out, std::vector<uint32_t>& restarts) {
    out.resize(n + SLACK);
    size_t o = 0, i = 0;
    while (i < n) {
        const uint8_t* ff = (const uint8_t*)memchr(d + i, 0xff, n - i);
        size_t run = ff ? (size_t)(ff - (d + i)) : n - i;
        memcpy(out.data() + o, d + i, run);
        o += run; i += run;
        if (!ff) break;
        if (i + 1 >= n) break;
        uint8_t m = d[i + 1];
        if (m == 0) { out[o++] = 0xff; i += 2; }
        else if (m >= 0xd0 && m <= 0xd7) { restarts.push_back((uint32_t)o); i += 2; }
        else if (m == 0xff) i += 1;
        else break;
    }
    memset(out.data() + o, 0, SLACK);
    out.resize(o + SLACK);
}

} // namespace

void qualityTables(int quality, uint16_t out[2][64]) {
    quality = std::max(1, std::min(100, quality));
    int scale = quality < 50 ? 5000 / quality : 200 - quality * 2;
    for (int i = 0; i < 64; i++) {
        out[0][i] = (uint16_t)std::max(1, std::min(255, (kLumQuant[i] * scale + 50) / 100));
        out[1][i] = (uint16_t)std::max(1, std::min(255, (kChromaQuant[i] * scale + 50) / 100));
    }
}

bool parse(const uint8_t* d, size_t n, Info& info) {
    info = Info();
    if (n < 4 || d[0] != 0xff || d[1] != 0xd8) { info.why = "not a JPEG"; return false; }
    uint16_t q[4][64];
    bool qset[4] = {false, false, false, false};
    Huff dc[4], ac[4];
    bool dcset[4] = {false, false, false, false}, acset[4] = {false, false, false, false};
    int ncomp = 0, compId[3] = {0, 0, 0}, compQ[3] = {0, 0, 0}, hs[3] = {0, 0, 0}, vs[3] = {0, 0, 0};
    bool frame = false;
    size_t i = 2;
    while (i + 4 <= n) {
        if (d[i] != 0xff) { info.why = "bad marker"; return false; }
        uint8_t m = d[i + 1];
        if (m == 0xff) { i++; continue; }
        if (m == 0xd8 || (m >= 0xd0 && m <= 0xd7) || m == 0x01) { i += 2; continue; }
        size_t len = ((size_t)d[i + 2] << 8) | d[i + 3];
        if (len < 2 || i + 2 + len > n) { info.why = "truncated segment"; return false; }
        const uint8_t* s = d + i + 4;
        size_t sl = len - 2;
        if (m == 0xdb) {
            size_t k = 0;
            while (k < sl) {
                int pq = s[k] >> 4, tq = s[k] & 15;
                if (tq > 3) { info.why = "bad DQT"; return false; }
                size_t need = pq ? 129 : 65;
                if (k + need > sl) { info.why = "bad DQT"; return false; }
                for (int z = 0; z < 64; z++) q[tq][kZigzag[z]] = pq ? (uint16_t)((s[k + 1 + 2 * z] << 8) | s[k + 2 + 2 * z]) : s[k + 1 + z];
                qset[tq] = true;
                k += need;
            }
        } else if (m == 0xc4) {
            size_t k = 0;
            while (k < sl) {
                if (k + 17 > sl) { info.why = "bad DHT"; return false; }
                int tc = s[k] >> 4, th = s[k] & 15;
                if (tc > 1 || th > 3) { info.why = "bad DHT"; return false; }
                Huff h;
                int total = 0;
                for (int l = 1; l <= 16; l++) { h.counts[l] = s[k + l]; total += h.counts[l]; }
                if (total > 256 || k + 17 + total > sl) { info.why = "bad DHT"; return false; }
                memcpy(h.symbols, s + k + 17, total);
                h.nsym = total;
                if (tc == 0) { dc[th] = h; dcset[th] = true; } else { ac[th] = h; acset[th] = true; }
                k += 17 + total;
            }
        } else if (m == 0xdd) {
            if (sl < 2) { info.why = "bad DRI"; return false; }
            info.restart = ((uint32_t)s[0] << 8) | s[1];
        } else if (m == 0xc0 || m == 0xc1) {
            if (sl < 6) { info.why = "bad SOF"; return false; }
            if (s[0] != 8) { info.why = "not 8-bit"; return false; }
            info.h = ((uint32_t)s[1] << 8) | s[2];
            info.w = ((uint32_t)s[3] << 8) | s[4];
            ncomp = s[5];
            if (ncomp != 3 || sl < 6 + 3 * 3) { info.why = "not 3 components"; return false; }
            for (int c = 0; c < 3; c++) {
                compId[c] = s[6 + c * 3];
                hs[c] = s[7 + c * 3] >> 4; vs[c] = s[7 + c * 3] & 15;
                compQ[c] = s[8 + c * 3] & 3;
            }
            if (hs[0] != 2 || vs[0] != 2 || hs[1] != 1 || vs[1] != 1 || hs[2] != 1 || vs[2] != 1) { info.why = "not 4:2:0"; return false; }
            frame = true;
        } else if (m >= 0xc2 && m <= 0xcf && m != 0xc4 && m != 0xc8 && m != 0xcc) {
            info.why = "progressive, lossless or arithmetic JPEG";
            return false;
        } else if (m == 0xda) {
            if (!frame) { info.why = "scan before frame"; return false; }
            if (sl < 1 || s[0] != 3 || sl < 1 + 3 * 2 + 3) { info.why = "not a single interleaved scan"; return false; }
            for (int c = 0; c < 3; c++) {
                if (s[1 + c * 2] != compId[c]) { info.why = "scan component order"; return false; }
                int td = s[2 + c * 2] >> 4, ta = s[2 + c * 2] & 15;
                if (td > 3 || ta > 3 || !dcset[td] || !acset[ta] || !qset[compQ[c]]) { info.why = "missing tables"; return false; }
                info.dc[c] = dc[td]; info.ac[c] = ac[ta];
                memcpy(info.quant[c], q[compQ[c]], sizeof(info.quant[c]));
            }
            if (s[7] != 0 || s[8] != 63 || s[9] != 0) { info.why = "not a sequential scan"; return false; }
            info.scan = d + i + 2 + len;
            info.scanSize = n - (i + 2 + len);
            if (info.w == 0 || info.h == 0) { info.why = "empty image"; return false; }
            info.fast = true;
            return true;
        } else if (m == 0xd9) {
            break;
        }
        i += 2 + len;
    }
    info.why = "no scan";
    return false;
}

namespace {

// One lookup turns a source AC symbol plus its value bits into output bits (standard table).
// Entry: [0,4) consumed bits (0 = not in the table), [4,9) output length, [9,16) zigzag advance
// (EOB = 127), [16,32) coefficient value, [38,64) output code left-aligned.
struct Xlat {
    static constexpr int BITS = 11;
    static constexpr int EOB = 127;
    static constexpr uint64_t CODE = ~0ull << 38;
    uint64_t e[1 << BITS];
    static uint64_t pack(uint64_t bits, int outLen, int used, int adv, int value) {
        return (bits << (64 - outLen)) | (uint64_t)used | ((uint64_t)outLen << 4) | ((uint64_t)adv << 9) | ((uint64_t)(uint16_t)(int16_t)value << 16);
    }
    void build(const Huff& h, const Enc& out) {
        memset(e, 0, sizeof(e));
        uint32_t code = 0;
        int k = 0;
        for (int l = 1; l <= 16; l++) {
            for (int i = 0; i < h.counts[l]; i++, k++, code++) {
                if (l > BITS) continue;
                const int rs = h.symbols[k], run = rs >> 4, sz = rs & 15;
                if (sz == 0) {
                    if ((rs != 0 && rs != 0xf0) || !out.len[rs]) continue;
                    uint64_t v = pack(out.code[rs], out.len[rs], l, rs ? 16 : EOB, 0);
                    for (uint32_t j = 0; j < (1u << (BITS - l)); j++) e[(code << (BITS - l)) | j] = v;
                    continue;
                }
                if (l + sz > BITS || !out.len[rs]) continue;
                const int total = l + sz;
                for (uint32_t raw = 0; raw < (1u << sz); raw++) {
                    uint64_t v = pack(((uint64_t)out.code[rs] << sz) | raw, out.len[rs] + sz, total, run + 1, extend(raw, sz));
                    uint32_t prefix = (code << sz) | raw;
                    for (uint32_t j = 0; j < (1u << (BITS - total)); j++) e[(prefix << (BITS - total)) | j] = v;
                }
            }
            code <<= 1;
        }
    }
};

// Two symbols per lookup, built from an Xlat: when the first table symbol is not an EOB and the
// next one also fits in the remaining index bits, both are consumed at once. Entry: [0,4) consumed
// bits (0 = not in the table), [4,10) output length, [10,17) zigzag advance (EOB = 127), [17,64)
// output code left-aligned. Every first symbol advances <= 16, so pairs are safe while k < 48.
struct Pair {
    static constexpr uint64_t CODE = ~0ull << 17;
    uint64_t e[1 << Xlat::BITS];
    void build(const Xlat& s) {
        const int B = Xlat::BITS;
        for (uint32_t i = 0; i < (1u << B); i++) {
            const uint64_t e1 = s.e[i];
            const int u1 = (int)(e1 & 15);
            if (!u1) { e[i] = 0; continue; }
            const int l1 = (int)((e1 >> 4) & 31), a1 = (int)((e1 >> 9) & 127);
            const uint64_t c1 = e1 & Xlat::CODE;
            uint64_t v = (uint64_t)u1 | ((uint64_t)l1 << 4) | ((uint64_t)a1 << 10) | (c1 & CODE);
            if (a1 != Xlat::EOB) {
                const uint64_t e2 = s.e[(i << u1) & ((1u << B) - 1)];
                const int u2 = (int)(e2 & 15), l2 = (int)((e2 >> 4) & 31), a2 = (int)((e2 >> 9) & 127);
                if (u2 && u1 + u2 <= B && l1 + l2 <= 47) {
                    const uint64_t code = c1 | ((e2 & Xlat::CODE) >> l1);
                    v = (uint64_t)(u1 + u2) | ((uint64_t)(l1 + l2) << 4) | ((uint64_t)(a2 == Xlat::EOB ? Xlat::EOB : a1 + a2) << 10) | (code & CODE);
                }
            }
            e[i] = v;
        }
    }
};

// Slot of a zigzag position (or position past the block end) in the 4x4 low corner; 16 = discard.
struct LowSlot {
    uint8_t s[256];
    LowSlot() {
        for (int i = 0; i < 256; i++) s[i] = 16;
        for (int k = 0; k < 64; k++) if (kLow4.idx[k] >= 0) s[k] = (uint8_t)kLow4.idx[k];
    }
};
const LowSlot kLowSlot;

// Columns of the 4x4 IDCT matrix: col[u][i] = M[i][u].
struct Idct4Cols {
    alignas(16) float col[4][4];
    Idct4Cols() { for (int u = 0; u < 4; u++) for (int i = 0; i < 4; i++) col[u][i] = kIdct4.m[i][u]; }
};
const Idct4Cols kIdct4Cols;

// Scaled 4x4 IDCT of quantized low coefficients (row-major 4x4) with dequantization dq (row-major 4x4).
inline void idct4(const int16_t* low, const float* dq, uint8_t* dst, size_t stride, uint32_t w, uint32_t h) {
    bool acZero = true;
    for (int i = 1; i < 16; i++) acZero &= low[i] == 0;
    if (acZero) {
        const uint8_t v = clamp8(low[0] * dq[0] * 0.125f + 128.f);
        if (w == 4) {
            const uint32_t v4 = v * 0x01010101u;
            for (uint32_t j = 0; j < h; j++) memcpy(dst + j * stride, &v4, 4);
        } else {
            for (uint32_t j = 0; j < h; j++) for (uint32_t i = 0; i < w; i++) dst[j * stride + i] = v;
        }
        return;
    }
#ifdef __AVX2__
    alignas(32) float F[16];
    __m256 f0 = _mm256_mul_ps(_mm256_cvtepi32_ps(_mm256_cvtepi16_epi32(_mm_loadu_si128((const __m128i*)low))), _mm256_loadu_ps(dq));
    __m256 f1 = _mm256_mul_ps(_mm256_cvtepi32_ps(_mm256_cvtepi16_epi32(_mm_loadu_si128((const __m128i*)(low + 8)))), _mm256_loadu_ps(dq + 8));
    _mm256_store_ps(F, f0);
    _mm256_store_ps(F + 8, f1);
    const __m128 m0 = _mm_load_ps(kIdct4Cols.col[0]), m1 = _mm_load_ps(kIdct4Cols.col[1]), m2 = _mm_load_ps(kIdct4Cols.col[2]), m3 = _mm_load_ps(kIdct4Cols.col[3]);
    __m128 t[4];
    for (int v = 0; v < 4; v++) {
        __m128 a = _mm_mul_ps(_mm_broadcast_ss(F + v * 4), m0);
        a = _mm_fmadd_ps(_mm_broadcast_ss(F + v * 4 + 1), m1, a);
        a = _mm_fmadd_ps(_mm_broadcast_ss(F + v * 4 + 2), m2, a);
        t[v] = _mm_fmadd_ps(_mm_broadcast_ss(F + v * 4 + 3), m3, a);
    }
    __m128i rows[4];
    const __m128 bias = _mm_set1_ps(128.f);
    for (int j = 0; j < 4; j++) {
        __m128 a = _mm_fmadd_ps(_mm_set1_ps(kIdct4.m[j][0]), t[0], bias);
        a = _mm_fmadd_ps(_mm_set1_ps(kIdct4.m[j][1]), t[1], a);
        a = _mm_fmadd_ps(_mm_set1_ps(kIdct4.m[j][2]), t[2], a);
        a = _mm_fmadd_ps(_mm_set1_ps(kIdct4.m[j][3]), t[3], a);
        rows[j] = _mm_cvtps_epi32(a);
    }
    __m128i p = _mm_packus_epi16(_mm_packs_epi32(rows[0], rows[1]), _mm_packs_epi32(rows[2], rows[3]));
    if (w == 4 && h == 4) {
        uint32_t r0 = (uint32_t)_mm_cvtsi128_si32(p), r1 = (uint32_t)_mm_extract_epi32(p, 1), r2 = (uint32_t)_mm_extract_epi32(p, 2), r3 = (uint32_t)_mm_extract_epi32(p, 3);
        memcpy(dst, &r0, 4); memcpy(dst + stride, &r1, 4); memcpy(dst + 2 * stride, &r2, 4); memcpy(dst + 3 * stride, &r3, 4);
        return;
    }
    alignas(16) uint8_t px[16];
    _mm_store_si128((__m128i*)px, p);
    for (uint32_t j = 0; j < h; j++) memcpy(dst + j * stride, px + j * 4, w);
#else
    float F[16], t[4][4];
    for (int i = 0; i < 16; i++) F[i] = low[i] * dq[i];
    for (int v = 0; v < 4; v++)
        for (int i = 0; i < 4; i++) t[v][i] = F[v * 4] * kIdct4.m[i][0] + F[v * 4 + 1] * kIdct4.m[i][1] + F[v * 4 + 2] * kIdct4.m[i][2] + F[v * 4 + 3] * kIdct4.m[i][3];
    for (uint32_t j = 0; j < h; j++)
        for (uint32_t i = 0; i < w; i++) dst[j * stride + i] = clamp8(kIdct4.m[j][0] * t[0][i] + kIdct4.m[j][1] * t[1][i] + kIdct4.m[j][2] * t[2][i] + kIdct4.m[j][3] * t[3][i] + 128.f);
#endif
}

#ifdef __AVX2__
// Two scaled 4x4 IDCTs at once (block A in the low 128-bit lane, B in the high one).
inline void idct4x2(const int16_t* la, const int16_t* lb, const float* dqa, const float* dqb, uint8_t* da, size_t sa, uint8_t* db, size_t sb) {
    __m256 F[4];
    for (int v = 0; v < 4; v++) {
        __m128i q = _mm_unpacklo_epi64(_mm_loadl_epi64((const __m128i*)(la + v * 4)), _mm_loadl_epi64((const __m128i*)(lb + v * 4)));
        __m256 d = _mm256_insertf128_ps(_mm256_castps128_ps256(_mm_loadu_ps(dqa + v * 4)), _mm_loadu_ps(dqb + v * 4), 1);
        F[v] = _mm256_mul_ps(_mm256_cvtepi32_ps(_mm256_cvtepi16_epi32(q)), d);
    }
    __m256 m[4];
    for (int u = 0; u < 4; u++) m[u] = _mm256_broadcast_ps((const __m128*)kIdct4Cols.col[u]);
    __m256 t[4];
    for (int v = 0; v < 4; v++) {
        __m256 a = _mm256_mul_ps(_mm256_shuffle_ps(F[v], F[v], 0x00), m[0]);
        a = _mm256_fmadd_ps(_mm256_shuffle_ps(F[v], F[v], 0x55), m[1], a);
        a = _mm256_fmadd_ps(_mm256_shuffle_ps(F[v], F[v], 0xaa), m[2], a);
        t[v] = _mm256_fmadd_ps(_mm256_shuffle_ps(F[v], F[v], 0xff), m[3], a);
    }
    const __m256 bias = _mm256_set1_ps(128.f);
    __m256i r[4];
    for (int j = 0; j < 4; j++) {
        __m256 a = _mm256_fmadd_ps(_mm256_set1_ps(kIdct4.m[j][0]), t[0], bias);
        a = _mm256_fmadd_ps(_mm256_set1_ps(kIdct4.m[j][1]), t[1], a);
        a = _mm256_fmadd_ps(_mm256_set1_ps(kIdct4.m[j][2]), t[2], a);
        a = _mm256_fmadd_ps(_mm256_set1_ps(kIdct4.m[j][3]), t[3], a);
        r[j] = _mm256_cvtps_epi32(a);
    }
    __m256i p = _mm256_packus_epi16(_mm256_packs_epi32(r[0], r[1]), _mm256_packs_epi32(r[2], r[3]));
    __m128i pa = _mm256_castsi256_si128(p), pb = _mm256_extracti128_si256(p, 1);
    uint32_t w;
    w = (uint32_t)_mm_cvtsi128_si32(pa); memcpy(da, &w, 4);
    w = (uint32_t)_mm_extract_epi32(pa, 1); memcpy(da + sa, &w, 4);
    w = (uint32_t)_mm_extract_epi32(pa, 2); memcpy(da + 2 * sa, &w, 4);
    w = (uint32_t)_mm_extract_epi32(pa, 3); memcpy(da + 3 * sa, &w, 4);
    w = (uint32_t)_mm_cvtsi128_si32(pb); memcpy(db, &w, 4);
    w = (uint32_t)_mm_extract_epi32(pb, 1); memcpy(db + sb, &w, 4);
    w = (uint32_t)_mm_extract_epi32(pb, 2); memcpy(db + 2 * sb, &w, 4);
    w = (uint32_t)_mm_extract_epi32(pb, 3); memcpy(db + 3 * sb, &w, 4);
}
#endif

// Pair of 4x4 tiles: both full tiles inside the planes use the paired IDCT, else one at a time.
inline void idct4pair(const int16_t* la, const int16_t* lb, const float* dqa, const float* dqb,
                      uint8_t* da, size_t sa, uint32_t wa, uint32_t ha, uint8_t* db, size_t sb, uint32_t wb, uint32_t hb) {
#ifdef __AVX2__
    if (wa == 4 && ha == 4 && wb == 4 && hb == 4) {
        __m128i oa = _mm_or_si128(_mm_srli_si128(_mm_loadu_si128((const __m128i*)la), 2), _mm_loadu_si128((const __m128i*)(la + 8)));
        __m128i ob = _mm_or_si128(_mm_srli_si128(_mm_loadu_si128((const __m128i*)lb), 2), _mm_loadu_si128((const __m128i*)(lb + 8)));
        if (!_mm_testz_si128(oa, oa) && !_mm_testz_si128(ob, ob)) { idct4x2(la, lb, dqa, dqb, da, sa, db, sb); return; }
    }
#endif
    if (wa && ha) idct4(la, dqa, da, sa, wa, ha);
    if (wb && hb) idct4(lb, dqb, db, sb, wb, hb);
}

struct Scan {
    const Info* info;
    Dec dc[3], ac[3];
    const uint64_t* xt[3];
    const uint64_t* xp[3];
    bool same[3];
    float requant[3][64];
    alignas(32) float lowdq[3][16];
    Bytes data;                  // unstuffed, SLACK zero bytes at the end
    size_t size = 0;             // unstuffed length
    std::vector<uint32_t> restarts;
};

// Bit state of the scan: reader (rb/rn/rp) and output writer (op/oa/on, pending bits at the top).
struct St {
    uint64_t rb;
    int rn;
    const uint8_t* rp;
    uint8_t* op;
    uint64_t oa;
    int on;
};

#define CNXT_REFILL() do { rb |= loadBe64(rp) >> rn; rp += (63 - rn) >> 3; rn |= 56; } while (0)
#define CNXT_PUT(top, len) do { oa |= (top) >> on; on += (len); uint64_t v_ = __builtin_bswap64(oa); memcpy(op, &v_, 8); op += on >> 3; oa <<= on & ~7; on &= 7; } while (0)

// Transcodes one MCU (all components share the output quantization). A refill leaves >= 56 bits
// and a table symbol takes <= 11, so four table symbols run per refill; long codes refill around
// themselves. With HALF the low 4x4 quantized coefficients of each block land in low[b].
template <bool HALF>
__attribute__((noinline)) bool fastMcu(const Scan& S, St& st, int* pred, Mcu& m, int16_t (*low)[17]) {
    const Tables& T = tables();
    uint64_t rb = st.rb, oa = st.oa;
    int rn = st.rn, on = st.on;
    const uint8_t* rp = st.rp;
    uint8_t* op = st.op;
    for (int b = 0; b < 6; b++) {
        const int c = b < 4 ? 0 : b - 3;
        const Dec& dec = S.ac[c];
        const Enc& enc = T.acEnc[c ? 1 : 0];
        const uint64_t* xt = S.xt[c];
        int16_t* lo = low[b];
        CNXT_REFILL();
        {
            const Dec& dd = S.dc[c];
            uint32_t fe = dd.fast[rb >> (64 - Dec::FAST)];
            int l, s;
            if (fe) { l = (int)(fe >> 8); s = (int)(fe & 255); }
            else {
                uint32_t cc = (uint32_t)(rb >> 48);
                l = Dec::FAST + 1;
                while (cc >= dd.maxcode[l]) l++;
                if (l > 16) return false;
                s = dd.symbols[(int)(cc >> (16 - l)) + dd.delta[l]];
            }
            if (s > 11) return false;
            rb <<= l; rn -= l;
            if (s) { pred[c] += extend((uint32_t)(rb >> (64 - s)), s); rb <<= s; rn -= s; }
        }
        m.dc[b] = (int16_t)pred[c];
        if (HALF) { memset(lo, 0, 17 * sizeof(int16_t)); lo[0] = (int16_t)pred[c]; }
        uint8_t* const op0 = op;
        const int on0 = on;
        const uint64_t* xp = S.xp[c];
        int k = 1;
        // Symbol not in the tables: canonical decode (refilling first) and the standard code.
#define CNXT_SLOW() do { \
            if (rn < 32) CNXT_REFILL(); \
            uint32_t fe = dec.fast[rb >> (64 - Dec::FAST)]; \
            int l, rs; \
            if (fe) { l = (int)(fe >> 8); rs = (int)(fe & 255); } \
            else { \
                uint32_t cc = (uint32_t)(rb >> 48); \
                l = Dec::FAST + 1; \
                while (cc >= dec.maxcode[l]) l++; \
                if (l > 16) return false; \
                rs = dec.symbols[(int)(cc >> (16 - l)) + dec.delta[l]]; \
            } \
            rb <<= l; rn -= l; \
            const int run = rs >> 4, sz = rs & 15; \
            if (sz == 0) { \
                if ((rs != 0 && rs != 0xf0) || !enc.len[rs]) return false; \
                CNXT_PUT((uint64_t)enc.code[rs] << (64 - enc.len[rs]), enc.len[rs]); \
                k = rs ? k + 16 : 64; \
            } else { \
                k += run; \
                if (k > 63 || !enc.len[rs]) return false; \
                const uint32_t raw = (uint32_t)(rb >> (64 - sz)); \
                rb <<= sz; rn -= sz; \
                if (HALF) lo[kLowSlot.s[k]] = (int16_t)extend(raw, sz); \
                const int len = enc.len[rs] + sz; \
                CNXT_PUT((((uint64_t)enc.code[rs] << sz) | raw) << (64 - len), len); \
                k++; \
            } \
            if (k >= 64) goto blockDone; \
        } while (0)
        // 1. with HALF, symbols up to zigzag 24 (the low 4x4 corner) are captured one at a time
        if (HALF) {
            for (;;) {
                CNXT_REFILL();
                for (int u = 0; u < 4; u++) {
                    const uint64_t x = xt[rb >> (64 - Xlat::BITS)];
                    const int used = (int)(x & 15);
                    if (__builtin_expect(used != 0, 1)) {
                        rb <<= used; rn -= used;
                        const int adv = (int)((x >> 9) & 127);
                        lo[kLowSlot.s[k + adv - 1]] = (int16_t)(x >> 16);
                        k += adv;
                        CNXT_PUT(x & Xlat::CODE, (int)((x >> 4) & 31));
                        if (k > 24) {
                            if (k >= 64) {
                                if (k > 64 && adv != Xlat::EOB) return false;
                                goto blockDone;
                            }
                            goto pairs;
                        }
                        continue;
                    }
                    CNXT_SLOW();
                    if (k > 24) goto pairs;
                    CNXT_REFILL();
                }
            }
        }
    pairs:
        // 2. two symbols per lookup while k < 48
        while (k < 48) {
            CNXT_REFILL();
            for (int u = 0; u < 4; u++) {
                const uint64_t x = xp[rb >> (64 - Xlat::BITS)];
                const int used = (int)(x & 15);
                if (__builtin_expect(used != 0, 1)) {
                    rb <<= used; rn -= used;
                    const int adv = (int)((x >> 10) & 127);
                    k += adv;
                    CNXT_PUT(x & Pair::CODE, (int)((x >> 4) & 63));
                    if (k >= 48) {
                        if (k >= 64) {
                            if (k > 64 && adv != Xlat::EOB) return false;
                            goto blockDone;
                        }
                        goto singles;
                    }
                    continue;
                }
                CNXT_SLOW();
                if (k >= 48) goto singles;
                CNXT_REFILL();
            }
        }
    singles:
        // 3. the tail of the block one symbol at a time
        for (;;) {
            CNXT_REFILL();
            for (int u = 0; u < 4; u++) {
                const uint64_t x = xt[rb >> (64 - Xlat::BITS)];
                const int used = (int)(x & 15);
                if (__builtin_expect(used != 0, 1)) {
                    rb <<= used; rn -= used;
                    const int adv = (int)((x >> 9) & 127);
                    k += adv;
                    CNXT_PUT(x & Xlat::CODE, (int)((x >> 4) & 31));
                    if (k >= 64) {
                        if (k > 64 && adv != Xlat::EOB) return false;
                        goto blockDone;
                    }
                    continue;
                }
                CNXT_SLOW();
                CNXT_REFILL();
            }
        }
#undef CNXT_SLOW
    blockDone:
        m.len[b] = (uint16_t)((op - op0) * 8 + on - on0);
    }
#undef CNXT_REFILL
#undef CNXT_PUT
    st.rb = rb; st.rn = rn; st.rp = rp; st.op = op; st.oa = oa; st.on = on;
    return true;
}

// MCU whose quantization differs from the output: decode, requantize, encode.
bool slowMcu(const Scan& S, Reader& r, BitWriter& w, int* pred, Mcu& m, int16_t (*low)[17], bool half) {
    const Tables& T = tables();
    int16_t zz[64];
    for (int b = 0; b < 6; b++) {
        const int c = b < 4 ? 0 : b - 3;
        r.refill();
        int s = r.decode(S.dc[c]);
        if (s < 0 || s > 11) return false;
        if (s) pred[c] += extend(r.bits(s), s);
        memset(zz, 0, sizeof(zz));
        if (!decodeAc(r, S.ac[c], zz)) return false;
        if (half) {
            memset(low[b], 0, 17 * sizeof(int16_t));
            low[b][0] = (int16_t)pred[c];
            for (int k = 1; k <= 24; k++) if (kLow4.idx[k] >= 0) low[b][kLow4.idx[k]] = zz[k];
        }
        m.dc[b] = (int16_t)(S.same[c] ? pred[c] : (int)std::lrintf(pred[c] * S.requant[c][0]));
        if (!S.same[c]) for (int k = 1; k < 64; k++) if (zz[k]) zz[k] = (int16_t)std::lrintf(zz[k] * S.requant[c][kZigzag[k]]);
        const uint64_t before = w.bitPos();
        w.reserve(1024);
        encodeAc(w, T.acEnc[c ? 1 : 0], zz);
        m.len[b] = (uint16_t)(w.bitPos() - before);
    }
    return true;
}

template <bool HALF>
bool scanAll(Scan& S, Coded& out, BitWriter& w, Planes* half, std::string& err) {
    const Info& info = *S.info;
    const size_t nmcu = (size_t)out.mcusX * out.mcusY;
    const uint32_t hw = HALF ? half->w : 0, hh = HALF ? half->h : 0, hcw = HALF ? half->cw() : 0, hch = HALF ? half->ch() : 0;
    const uint8_t* const dataEnd = S.data.data() + S.size;
    const bool allSame = S.same[0] && S.same[1] && S.same[2];
    St st{0, 0, S.data.data(), nullptr, 0, 0};
    int pred[3] = {0, 0, 0};
    size_t restartIdx = 0;
    int16_t low[6][17];
    uint32_t mx = 0, my = 0, toRestart = info.restart;
    for (size_t mi = 0; mi < nmcu; mi++, mx++) {
        if (mx == out.mcusX) { mx = 0; my++; }
        if (info.restart && mi && --toRestart == 0) {
            toRestart = info.restart;
            if (restartIdx >= S.restarts.size()) { err = "missing restart marker"; return false; }
            st.rp = S.data.data() + S.restarts[restartIdx++];
            st.rb = 0; st.rn = 0;
            pred[0] = pred[1] = pred[2] = 0;
        }
        if (st.rp > dataEnd + 8) { err = "corrupt JPEG data (scan overrun)"; return false; }
        Mcu& m = out.mcus[mi];
        if (mx == 0) w.reserve((size_t)out.mcusX * 2048 + 16384);   // an MCU never codes to more than 2 KB
        const uint64_t startBit = w.bitPos();
        if (startBit > 0xffffffffull - 65536) { err = "texture too large for the transcoder"; return false; }
        m.start = (uint32_t)startBit;
        if (allSame) {
            st.op = w.buf.data() + w.pos; st.oa = w.acc; st.on = w.n;
            if (!fastMcu<HALF>(S, st, pred, m, low)) { err = "corrupt JPEG data"; return false; }
            w.pos = (size_t)(st.op - w.buf.data()); w.acc = st.oa; w.n = st.on;
        } else {
            Reader r(S.data.data(), S.size + SLACK - 8);
            r.p = st.rp; r.buf = st.rb; r.n = st.rn;
            if (!slowMcu(S, r, w, pred, m, low, HALF)) { err = "corrupt JPEG data"; return false; }
            st.rp = r.p; st.rb = r.buf; st.rn = r.n;
        }
        if (HALF) {
            auto ext = [](uint32_t p, uint32_t n) { return p < n ? std::min(4u, n - p) : 0u; };
            for (int r = 0; r < 2; r++) {
                const uint32_t py = my * 8 + r * 4, px = mx * 8;
                const uint32_t h4 = ext(py, hh);
                if (!h4) continue;
                uint8_t* row = half->y.data() + (size_t)py * hw;
                idct4pair(low[r * 2], low[r * 2 + 1], S.lowdq[0], S.lowdq[0], row + std::min(px, hw), hw, ext(px, hw), h4, row + std::min(px + 4, hw), hw, ext(px + 4, hw), h4);
            }
            const uint32_t px = mx * 4, py = my * 4, cw4 = ext(px, hcw), ch4 = ext(py, hch);
            if (cw4 && ch4) {
                const size_t o = (size_t)py * hcw + px;
                idct4pair(low[4], low[5], S.lowdq[1], S.lowdq[2], half->cb.data() + o, hcw, cw4, ch4, half->cr.data() + o, hcw, cw4, ch4);
            }
        }
    }
    return true;
}

} // namespace

bool transcode(const Info& info, const uint16_t q[2][64], Coded& out, Planes* half, std::string& err) {
    const Tables& T = tables();
    static thread_local Scan S;
    static thread_local Xlat xlat[3];
    static thread_local Pair pair[3];
    S.info = &info;
    for (int c = 0; c < 3; c++) {
        if (!S.dc[c].build(info.dc[c].counts, info.dc[c].symbols) || !S.ac[c].build(info.ac[c].counts, info.ac[c].symbols)) { err = "invalid Huffman table"; return false; }
        S.same[c] = memcmp(info.quant[c], q[c ? 1 : 0], sizeof(uint16_t) * 64) == 0;
        S.xt[c] = xlat[c].e;
        S.xp[c] = pair[c].e;
        // Cb and Cr normally share their table: one copy keeps the lookups in L1
        if (S.same[c]) {
            if (c == 2 && S.same[1] && memcmp(&info.ac[2], &info.ac[1], sizeof(Huff)) == 0) { S.xt[2] = xlat[1].e; S.xp[2] = pair[1].e; }
            else { xlat[c].build(info.ac[c], T.acEnc[c ? 1 : 0]); pair[c].build(xlat[c]); }
        }
        for (int i = 0; i < 64; i++) S.requant[c][i] = (float)info.quant[c][i] / (float)q[c ? 1 : 0][i];
        for (int r = 0; r < 4; r++) for (int cc = 0; cc < 4; cc++) S.lowdq[c][r * 4 + cc] = (float)info.quant[c][r * 8 + cc];
    }
    S.restarts.clear();
    unstuff(info.scan, info.scanSize, S.data, S.restarts);
    S.size = S.data.size() - SLACK;

    out.mcusX = (info.w + 15) / 16;
    out.mcusY = (info.h + 15) / 16;
    out.mcus.resize((size_t)out.mcusX * out.mcusY);
    BitWriter w;
    w.buf.resize(std::max<size_t>(65536, S.size + S.size / 8));
    if (half) half->resize((info.w + 1) / 2, (info.h + 1) / 2);
    bool ok = half ? scanAll<true>(S, out, w, half, err) : scanAll<false>(S, out, w, half, err);
    if (!ok) return false;
    w.reserve(16);
    w.flush(false);
    w.buf.resize(w.pos + 16);
    memset(w.buf.data() + w.pos, 0, 16);
    out.bits = std::move(w.buf);
    return true;
}

// ---------------------------------------------------------------- writer

void BitWriter::flush(bool ones) {
    int pad = (8 - n) & 7;
    if (pad) put(ones ? (1u << pad) - 1 : 0, pad);
}

void Writer::begin(uint32_t w, uint32_t h, const uint16_t q[2][64]) {
    header_.clear();
    auto b = [&](int v) { header_.push_back((uint8_t)v); };
    auto w16 = [&](int v) { b(v >> 8); b(v & 255); };
    b(0xff); b(0xd8);
    b(0xff); b(0xe0); w16(16); b('J'); b('F'); b('I'); b('F'); b(0); b(1); b(1); b(0); w16(1); w16(1); b(0); b(0);
    b(0xff); b(0xdb); w16(2 + 65 * 2);
    for (int t = 0; t < 2; t++) { b(t); for (int z = 0; z < 64; z++) b(q[t][kZigzag[z]]); }
    b(0xff); b(0xc0); w16(17); b(8); w16((int)h); w16((int)w); b(3);
    b(1); b(0x22); b(0); b(2); b(0x11); b(1); b(3); b(0x11); b(1);
    b(0xff); b(0xc4); w16(2 + (17 + 12) * 2 + (17 + 162) * 2);
    auto table = [&](int cls, const uint8_t* bits, const uint8_t* vals, int nv) {
        b(cls);
        for (int l = 1; l <= 16; l++) b(bits[l]);
        for (int i = 0; i < nv; i++) b(vals[i]);
    };
    table(0x00, kDcLumBits, kDcVal, 12);
    table(0x10, kAcLumBits, kAcLumVal, 162);
    table(0x01, kDcChromaBits, kDcVal, 12);
    table(0x11, kAcChromaBits, kAcChromaVal, 162);
    b(0xff); b(0xda); w16(12); b(3); b(1); b(0x00); b(2); b(0x11); b(3); b(0x11); b(0); b(63); b(0);
    if (w_.buf.size() < 65536) w_.buf.resize(65536);
    w_.pos = 0; w_.acc = 0; w_.n = 0;
    pred_[0] = pred_[1] = pred_[2] = 0;
}

inline void Writer::dc(int comp, int v) {
    const Enc& e = tables().dcEnc[comp ? 1 : 0];
    int diff = v - pred_[comp];
    pred_[comp] = v;
    int s = bitCount(diff);
    uint32_t raw = (uint32_t)(diff < 0 ? diff - 1 : diff) & ((1u << s) - 1);
    w_.put(((uint32_t)e.code[s] << s) | raw, e.len[s] + s);
}

#define CNXT_PUT(top, len) do { oa |= (top) >> on; on += (len); uint64_t v_ = __builtin_bswap64(oa); memcpy(op, &v_, 8); op += on >> 3; oa <<= on & ~7; on &= 7; } while (0)

void Writer::copyMcus(const Coded& src, const Mcu* m, size_t count) {
    size_t bytes = 0;
    for (size_t i = 0; i < count; i++) bytes += 64 + (size_t)(m[i].len[0] + m[i].len[1] + m[i].len[2] + m[i].len[3] + m[i].len[4] + m[i].len[5]) / 8;
    w_.reserve(bytes + 64);
    const Tables& T = tables();
    const uint8_t* bits = src.bits.data();
    uint8_t* const base = w_.buf.data();
    uint8_t* op = base + w_.pos;
    uint64_t oa = w_.acc;
    int on = w_.n;
    int p0 = pred_[0], p1 = pred_[1], p2 = pred_[2];
    for (size_t i = 0; i < count; i++) {
        const Mcu& mc = m[i];
        uint64_t at = mc.start;
        for (int b = 0; b < 6; b++) {
            int& pred = b < 4 ? p0 : (b == 4 ? p1 : p2);
            const Enc& e = T.dcEnc[b < 4 ? 0 : 1];
            const int diff = mc.dc[b] - pred;
            pred = mc.dc[b];
            const int s = bitCount(diff);
            const uint32_t raw = (uint32_t)(diff < 0 ? diff - 1 : diff) & ((1u << s) - 1);
            const int dl = e.len[s] + s;
            CNXT_PUT((((uint64_t)e.code[s] << s) | raw) << (64 - dl), dl);
            uint32_t len = mc.len[b];
            while (len > 56) {
                CNXT_PUT((loadBe64(bits + (at >> 3)) << (at & 7)) & (~0ull << 8), 56);
                at += 56; len -= 56;
            }
            if (len) { CNXT_PUT((loadBe64(bits + (at >> 3)) << (at & 7)) & (~0ull << (64 - len)), (int)len); at += len; }
        }
    }
    pred_[0] = p0; pred_[1] = p1; pred_[2] = p2;
    w_.pos = (size_t)(op - base); w_.acc = oa; w_.n = on;
}

void Writer::flatMcu(int16_t y, int16_t cb, int16_t cr) {
    w_.reserve(64);
    const Tables& T = tables();
    for (int b = 0; b < 6; b++) {
        const int c = b < 4 ? 0 : b - 3;
        dc(c, c == 0 ? y : (c == 1 ? cb : cr));
        w_.put(T.acEnc[c ? 1 : 0].code[0], T.acEnc[c ? 1 : 0].len[0]);
    }
}

namespace {

// Zigzag bit mask from a natural-order bit mask, one lookup per byte.
struct ZigMask {
    uint64_t t[8][256];
    ZigMask() {
        int zpos[64];
        for (int k = 0; k < 64; k++) zpos[kZigzag[k]] = k;
        for (int j = 0; j < 8; j++)
            for (int v = 0; v < 256; v++) {
                uint64_t m = 0;
                for (int b = 0; b < 8; b++) if (v & (1 << b)) m |= 1ull << zpos[j * 8 + b];
                t[j][v] = m;
            }
    }
};
const ZigMask kZigMask;

inline uint64_t nonzeroZigzag(const int16_t* nat) {
#ifdef __AVX2__
    const __m256i z = _mm256_setzero_si256();
    uint64_t m = 0;
    for (int i = 0; i < 4; i++) {
        uint32_t e = (uint32_t)_mm256_movemask_epi8(_mm256_cmpeq_epi16(_mm256_loadu_si256((const __m256i*)(nat + i * 16)), z));
        m |= (uint64_t)(uint16_t)~_pext_u32(e, 0x55555555u) << (i * 16);
    }
#else
    uint64_t m = 0;
    for (int i = 0; i < 64; i++) if (nat[i]) m |= 1ull << i;
#endif
    uint64_t z64 = 0;
    for (int j = 0; j < 8; j++) z64 |= kZigMask.t[j][(m >> (j * 8)) & 255];
    return z64;
}

} // namespace

void Writer::codedMcu(const int16_t blocks[6][64]) {
    w_.reserve(6 * 64 * 4 + 64);
    const Tables& T = tables();
    uint8_t* const base = w_.buf.data();
    uint8_t* op = base + w_.pos;
    uint64_t oa = w_.acc;
    int on = w_.n;
    for (int b = 0; b < 6; b++) {
        const int c = b < 4 ? 0 : b - 3, tc = c ? 1 : 0;
        const int16_t* nat = blocks[b];
        const Enc& de = T.dcEnc[tc];
        const Enc& ae = T.acEnc[tc];
        const int diff = nat[0] - pred_[c];
        pred_[c] = nat[0];
        int s = bitCount(diff);
        uint32_t raw = (uint32_t)(diff < 0 ? diff - 1 : diff) & ((1u << s) - 1);
        int len = de.len[s] + s;
        CNXT_PUT((((uint64_t)de.code[s] << s) | raw) << (64 - len), len);
        uint64_t m = nonzeroZigzag(nat) & ~1ull;
        int last = 0;
        while (m) {
            const int k = __builtin_ctzll(m);
            m &= m - 1;
            int run = k - last - 1;
            while (run >= 16) { CNXT_PUT((uint64_t)ae.code[0xf0] << (64 - ae.len[0xf0]), ae.len[0xf0]); run -= 16; }
            const int v = nat[kZigzag[k]];
            s = bitCount(v);
            raw = (uint32_t)(v < 0 ? v - 1 : v) & ((1u << s) - 1);
            const int rs = (run << 4) | s;
            len = ae.len[rs] + s;
            CNXT_PUT((((uint64_t)ae.code[rs] << s) | raw) << (64 - len), len);
            last = k;
        }
        if (last != 63) CNXT_PUT((uint64_t)ae.code[0] << (64 - ae.len[0]), ae.len[0]);
    }
    w_.pos = (size_t)(op - base); w_.acc = oa; w_.n = on;
}

#undef CNXT_PUT

void Writer::finish(std::vector<uint8_t>& out) {
    w_.reserve(64);   // input slack for the 32-byte loads of the stuffing loop
    w_.flush(true);
    const size_t n = w_.pos;
    const uint8_t* s = w_.buf.data();
    size_t ff = 0, i = 0;
#ifdef __AVX2__
    const __m256i all = _mm256_set1_epi8((char)0xff);
    for (; i + 32 <= n; i += 32) ff += (size_t)__builtin_popcount((uint32_t)_mm256_movemask_epi8(_mm256_cmpeq_epi8(_mm256_loadu_si256((const __m256i*)(s + i)), all)));
#endif
    for (; i < n; i++) ff += s[i] == 0xff;
    const size_t total = header_.size() + n + ff + 2;
    out.resize(total + 64);   // slack for the overlapping 32-byte stores below
    memcpy(out.data(), header_.data(), header_.size());
    uint8_t* o = out.data() + header_.size();
    i = 0;
#ifdef __AVX2__
    for (; i + 32 <= n; i += 32) {
        const __m256i v = _mm256_loadu_si256((const __m256i*)(s + i));
        uint32_t mk = (uint32_t)_mm256_movemask_epi8(_mm256_cmpeq_epi8(v, all));
        _mm256_storeu_si256((__m256i*)o, v);
        if (!mk) { o += 32; continue; }
        // runs ending at each 0xff, each followed by the stuffed zero; stores overlap
        uint32_t start = 0;
        while (mk) {
            const uint32_t p = (uint32_t)__builtin_ctz(mk);
            mk &= mk - 1;
            o += p + 1 - start;
            *o++ = 0;
            start = p + 1;
            _mm256_storeu_si256((__m256i*)o, _mm256_loadu_si256((const __m256i*)(s + i + start)));
        }
        o += 32 - start;
    }
#endif
    for (; i < n; i++) { const uint8_t b = s[i]; *o++ = b; if (b == 0xff) *o++ = 0; }
    *o++ = 0xff; *o++ = 0xd9;
    out.resize(total);
}

// ---------------------------------------------------------------- DCT

void reciprocals(const uint16_t* q, float* out) {
    for (int i = 0; i < 64; i++) out[i] = 1.0f / q[i];
}

void fdctQuant(const uint8_t* src, size_t stride, const float* recip, int16_t* out) {
#ifdef __AVX2__
    __m256 t[8];
    const __m256 bias = _mm256_set1_ps(128.f);
    __m256 ct[8];
    for (int k = 0; k < 8; k++) ct[k] = _mm256_load_ps(kDct.ct[k]);
    // samples - 128 as floats (exact), then T = X C^T: T[y][u] = sum_x X[y][x] C[u][x]
    alignas(32) float xs[64];
    for (int y = 0; y < 8; y++)
        _mm256_store_ps(xs + y * 8, _mm256_sub_ps(_mm256_cvtepi32_ps(_mm256_cvtepu8_epi32(_mm_loadl_epi64((const __m128i*)(src + y * stride)))), _mm256_set1_ps(128.f)));
    for (int y = 0; y < 8; y++) {
        __m256 acc = _mm256_mul_ps(_mm256_broadcast_ss(xs + y * 8), ct[0]);
        for (int k = 1; k < 8; k++) acc = _mm256_fmadd_ps(_mm256_broadcast_ss(xs + y * 8 + k), ct[k], acc);
        t[y] = acc;
    }
    (void)bias;
    // F = C T: F[v][:] = sum_y C[v][y] T[y][:]
    for (int v = 0; v < 8; v++) {
        __m256 acc = _mm256_mul_ps(_mm256_set1_ps(kDct.c[v][0]), t[0]);
        for (int k = 1; k < 8; k++) acc = _mm256_fmadd_ps(_mm256_set1_ps(kDct.c[v][k]), t[k], acc);
        __m256i iv = _mm256_cvtps_epi32(_mm256_mul_ps(acc, _mm256_loadu_ps(recip + v * 8)));
        __m128i p = _mm_packs_epi32(_mm256_castsi256_si128(iv), _mm256_extracti128_si256(iv, 1));
        _mm_storeu_si128((__m128i*)(out + v * 8), p);
    }
#else
    float x[8][8], t[8][8];
    for (int y = 0; y < 8; y++) for (int i = 0; i < 8; i++) x[y][i] = (float)src[y * stride + i] - 128.f;
    for (int y = 0; y < 8; y++) for (int u = 0; u < 8; u++) { float a = 0; for (int i = 0; i < 8; i++) a += x[y][i] * kDct.c[u][i]; t[y][u] = a; }
    for (int v = 0; v < 8; v++) for (int u = 0; u < 8; u++) { float a = 0; for (int y = 0; y < 8; y++) a += kDct.c[v][y] * t[y][u]; out[v * 8 + u] = (int16_t)std::lrintf(a * recip[v * 8 + u]); }
#endif
}

namespace {

void idct8(const float* F, uint8_t* dst, size_t stride) {
    float t[8][8];
    // T = F C: T[v][x] = sum_u F[v][u] C[u][x]
    for (int v = 0; v < 8; v++)
        for (int x = 0; x < 8; x++) { float a = 0; for (int u = 0; u < 8; u++) a += F[v * 8 + u] * kDct.c[u][x]; t[v][x] = a; }
    for (int y = 0; y < 8; y++)
        for (int x = 0; x < 8; x++) { float a = 0; for (int v = 0; v < 8; v++) a += kDct.c[v][y] * t[v][x]; dst[y * stride + x] = clamp8(a + 128.f); }
}

} // namespace

void decodeMcu(const Coded& src, const Mcu& m, const uint16_t q[2][64], uint8_t y[256], uint8_t cb[64], uint8_t cr[64]) {
    const Tables& T = tables();
    Reader r(src.bits.data(), src.bits.size() - 8);
    uint64_t at = m.start;
    r.seek(src.bits.data() + (at >> 3));
    r.refill();
    r.skip((int)(at & 7));
    int16_t zz[64];
    float F[64];
    for (int b = 0; b < 6; b++) {
        const int c = b < 4 ? 0 : b - 3, tc = c ? 1 : 0;
        memset(zz, 0, sizeof(zz));
        zz[0] = m.dc[b];
        if (m.len[b]) decodeAc(r, T.acDec[tc], zz);
        for (int k = 0; k < 64; k++) F[kZigzag[k]] = (float)(zz[k] * q[tc][kZigzag[k]]);
        if (c == 0) idct8(F, y + (b >> 1) * 8 * 16 + (b & 1) * 8, 16);
        else idct8(F, c == 1 ? cb : cr, 8);
    }
}

void encodePlanes(const Planes& p, int quality, std::vector<uint8_t>& out) {
    uint16_t q[2][64];
    qualityTables(quality, q);
    alignas(32) float rq[2][64];
    reciprocals(q[0], rq[0]);
    reciprocals(q[1], rq[1]);
    static thread_local Writer wr;
    wr.begin(p.w, p.h, q);
    const uint32_t mx = (p.w + 15) / 16, my = (p.h + 15) / 16, cw = p.cw(), ch = p.ch();
    alignas(32) int16_t blocks[6][64];
    uint8_t ybuf[16 * 16], cbuf[2][8 * 8];
    for (uint32_t by = 0; by < my; by++) {
        for (uint32_t bx = 0; bx < mx; bx++) {
            const uint32_t x0 = bx * 16, y0 = by * 16;
            const uint8_t* ys;
            size_t ystride;
            if (x0 + 16 <= p.w && y0 + 16 <= p.h) { ys = p.y.data() + (size_t)y0 * p.w + x0; ystride = p.w; }
            else {
                for (uint32_t j = 0; j < 16; j++)
                    for (uint32_t i = 0; i < 16; i++) ybuf[j * 16 + i] = p.y[(size_t)std::min(y0 + j, p.h - 1) * p.w + std::min(x0 + i, p.w - 1)];
                ys = ybuf; ystride = 16;
            }
            for (int b = 0; b < 4; b++) fdctQuant(ys + (b >> 1) * 8 * ystride + (b & 1) * 8, ystride, rq[0], blocks[b]);
            const uint32_t cx0 = bx * 8, cy0 = by * 8;
            for (int c = 0; c < 2; c++) {
                const Bytes& pl = c ? p.cr : p.cb;
                if (cx0 + 8 <= cw && cy0 + 8 <= ch) fdctQuant(pl.data() + (size_t)cy0 * cw + cx0, cw, rq[1], blocks[4 + c]);
                else {
                    for (uint32_t j = 0; j < 8; j++)
                        for (uint32_t i = 0; i < 8; i++) cbuf[c][j * 8 + i] = pl[(size_t)std::min(cy0 + j, ch - 1) * cw + std::min(cx0 + i, cw - 1)];
                    fdctQuant(cbuf[c], 8, rq[1], blocks[4 + c]);
                }
            }
            wr.codedMcu(blocks);
        }
    }
    wr.finish(out);
}

} // namespace jpeg
} // namespace cnxt
