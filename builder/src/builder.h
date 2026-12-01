#pragma once
#include <cstdint>
#include <string>

namespace cnxt {

struct BuildOptions {
    std::string input, output, mtl, metadata;
    uint32_t faces_per_node = 32768;
    uint64_t max_texels = 8000000;
    int jpeg_quality = 90;
    uint32_t max_atlas = 4096;
    int margin = 4;
    uint32_t atlas_min_region = 32;
    uint32_t atlas_max_region = 1024;
    bool compress = true;
    double coord_quantization = 0.1;
    float scaling = 0.25f;   // per-level TEXTURE reduction (geometry is never simplified): the pyramid
                             // scales by sqrt(scaling) linearly per level, i.e. 0.25 = quarter the texels
                             // per level. Node granularity follows the texel budget until face/vertex
                             // caps stop the merge.
    int max_levels = 64;
    unsigned threads = 0;
    uint64_t memory_mb = 8000;
    bool normals = true;
    bool fill_background = true;
    int verbose = 0;
    bool progress = false;
    std::string dump_dir;   // debug: write node atlases / stats here
};

// Runs the whole build. Returns 0 on success; error messages are printed to stderr.
int runBuild(const BuildOptions& o);

} // namespace cnxt
