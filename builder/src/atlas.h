// Per-node texture atlas: packs the texture regions used by a node into one JPEG at the node's level
// and rewrites the node's UVs into atlas space (image convention, v=0 top). Level 0 regions are
// aligned to 16 px MCUs and copied in the DCT domain; coarser levels are packed as pixels.
#pragma once
#include "node_mesh.h"
#include "textures.h"
#include <string>
#include <vector>

namespace cnxt {

struct AtlasParams {
    int level = 0;
    int margin = 2;                   // pixels around each packed region (edge-replicated at texture bounds)
    uint32_t max_atlas = 4096;        // preferred cap for this node's atlas
    uint32_t max_atlas_hard = 0;      // fallback cap when packing fails at max_atlas (0 = no fallback)
    uint32_t min_atlas = 64;
    uint32_t min_region = 32;         // quadtree leaf size floor (pixels) when clustering faces in texture space
    uint32_t max_region = 1024;       // regions larger than this are subdivided
    int quality = 90;                 // JPEG quality (level 0 DCT copies use the level-0 tables)
};

struct AtlasRegion {
    uint32_t tex = NO_TEX;
    double x0 = 1e30, y0 = 1e30, x1 = -1e30, y1 = -1e30;  // face bbox union, level-L pixels
    int64_t px = 0, py = 0;     // source origin (may be negative: margin, edge-replicated)
    uint32_t pw = 0, ph = 0;    // source size
    int ax = 0, ay = 0;         // atlas position
    uint32_t aw = 0, ah = 0;    // atlas size (after downscale)
};

// Layout of a node atlas: everything but the pixels.
struct AtlasPlan {
    std::vector<AtlasRegion> regions;
    uint32_t w = 0, h = 0;
    int downscale = 0;
    bool dct = false;
    int level = 0, quality = 90;
};

struct AtlasResult {
    uint32_t w = 0, h = 0;
    float error = 0;            // world size of a texel at this level (Nexus texel metric)
    int downscale = 0;          // log2 of the extra downscale applied to make the regions fit
    bool dct = false;           // assembled in the DCT domain
    double packedArea = 0;      // packed region pixels (statistics)
    uint32_t clusters = 0;
    double faceTexels = 0;      // sum of face areas in level-L texels (the texels actually needed)
};

// Lays the atlas out and rewrites m's UVs into it (vertices may be duplicated where faces of different
// clusters share them; faces/patches keep their order); needs texture sizes only, not pixels. Never
// hangs: block size and downscale are bounded; returns false with `err` only when the regions cannot
// fit `max_atlas` even after 4x downscale.
bool planAtlas(NodeMesh& m, const Textures& tx, const AtlasParams& p, AtlasPlan& plan, AtlasResult& out, std::string& err);
// Produces the atlas JPEG of a plan.
void renderAtlas(const Textures& tx, const AtlasPlan& plan, std::vector<uint8_t>& jpeg);

} // namespace cnxt
