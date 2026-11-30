#pragma once
#include "types.h"
#include <functional>
#include <string>
#include <vector>

namespace cnxt {

struct ObjMaterial {
    std::string name;
    std::string map_Kd;       // resolved texture path, empty if none/missing
    std::string map_Kd_raw;   // as written in the MTL (for messages)
    float Kd[3] = {1.f, 1.f, 1.f};
};

struct ObjFace {
    uint32_t v[3];
    uint32_t vt[3];   // NO_INDEX if absent
    uint32_t vn[3];   // NO_INDEX if absent
    uint32_t material; // index into materials, NO_INDEX if none
};

constexpr uint32_t NO_INDEX = 0xffffffffu;

struct ObjMesh {
    std::vector<Vec3> positions;
    std::vector<Vec2> texcoords;
    std::vector<Vec3> normals;
    std::vector<uint8_t> colors;   // 3 bytes per position when has_colors
    bool has_colors = false;
    std::vector<ObjFace> faces;
    std::vector<ObjMaterial> materials;
    std::string obj_dir;
    std::vector<std::string> mtl_files;
    uint64_t dropped_degenerate = 0;
    uint64_t polygons_triangulated = 0;
};

using LogFn = std::function<void(const std::string&)>;

// Loads an OBJ (+ its MTL files, or `mtl_override` if given). Returns false with a message in `err`
// on malformed input; warnings go to `log`. Never throws.
bool loadObj(const std::string& path, const std::string& mtl_override, ObjMesh& out, std::string& err, const LogFn& log);

} // namespace cnxt
