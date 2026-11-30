// Spatial partition of a level's triangle soup into cells (future nodes).
#pragma once
#include "types.h"
#include <functional>
#include <string>
#include <vector>

namespace cnxt {

struct PartitionParams {
    uint32_t max_faces = 32768;     // faces per cell
    uint64_t max_texels = 8000000;  // sum of level-L texels referenced by a cell
    uint32_t max_vertices = 60000;  // welded vertex bound (uint16 indices, with headroom)
    int level = 0;                  // alternates the split frame between levels
};

struct Cell {
    std::vector<uint32_t> tris;     // indices into the level's triangle array
};

// texels(tri): texture area of a triangle at the current pyramid level (0 if untextured).
// weldCount(cell): number of distinct (pos,uv,tex) vertices; only consulted for cells with > 4000 faces.
// Never hangs: recursion is depth-bounded and a split that cannot separate a cell stops.
bool partitionTriangles(const std::vector<Tri>& tris, const PartitionParams& p,
                        const std::function<double(const Tri&)>& texels,
                        const std::function<size_t(const std::vector<uint32_t>&)>& weldCount,
                        std::vector<Cell>& cells, std::string& err);

} // namespace cnxt
