// Lightweight accumulating phase timers for -v builds (negligible overhead: one steady_clock read
// and one relaxed atomic add per scope). Purely diagnostic — never changes outputs.
#pragma once
#include <atomic>
#include <chrono>
#include <cstdint>

namespace cnxt {
namespace perf {

enum Phase : int { NodeMesh, OutTris, Cluster, Pack, ReadRegion, Downscale, Blit, Fill, UvErr, Jpeg, Serialize, Corto, Pyramid, PngDecode, TexWrite, Convert, Partition, DctAtlas, PixelEncode, FileWrite, COUNT };

inline std::atomic<uint64_t> ns[COUNT];
inline std::atomic<uint64_t> calls[COUNT];

inline const char* name(int p) {
    static const char* names[COUNT] = {"nodeMesh", "outTris", "atlas.cluster", "atlas.pack", "atlas.readRegion",
                                       "atlas.downscale", "atlas.blit", "atlas.fill", "atlas.uv+error", "jpegEncode",
                                       "serialize", "cortoEncode", "pyramidResample", "textureDecode", "texLevelWrite", "convertToRGB8",
                                       "partition", "atlas.dctAssemble", "atlas.pixelEncode", "fileWrite"};
    return names[p];
}

inline uint64_t now() {
    return (uint64_t)std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

struct Scope {
    Phase p;
    uint64_t t0;
    explicit Scope(Phase ph) : p(ph), t0(now()) {}
    ~Scope() {
        ns[p].fetch_add(now() - t0, std::memory_order_relaxed);
        calls[p].fetch_add(1, std::memory_order_relaxed);
    }
};

} // namespace perf
} // namespace cnxt
