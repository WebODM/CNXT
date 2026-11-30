// Per-cell indexed mesh: welding, patch grouping, bounds, serialization.
#pragma once
#include "nxt_format.h"
#include "types.h"
#include <vector>

namespace cnxt {

struct NodeMesh {
    std::vector<Vtx> verts;        // welded on (position, uv, tex)
    std::vector<uint32_t> vtex;    // texture id per vertex (NO_TEX if untextured)
    std::vector<uint32_t> idx;     // 3 per face, faces sorted by source node
    std::vector<uint32_t> ftex;    // texture id per face
    std::vector<uint32_t> fnode;   // source node per face (creation id, NO_NODE at level 0)
    std::vector<nxt::Patch> patches; // node = source id (NO_NODE = leaf), triangle_offset = END, texture = NO_TEX
    size_t faceCount() const { return idx.size() / 3; }
};

// Sets Tri::id: corners with equal (position, uv, texture) share an id. Returns the id count.
uint32_t assignWeldIds(std::vector<Tri>& tris);
// Builds the welded mesh for one cell. Degenerate faces (repeated vertex after welding) are dropped.
// parentTag[tri] = node of the previous level holding the triangle (patch provenance); null at level 0.
void buildNodeMesh(const std::vector<Tri>& tris, const std::vector<uint32_t>& cell, const uint32_t* parentTag, NodeMesh& out);
size_t weldedVertexCount(const std::vector<Tri>& tris, const std::vector<uint32_t>& cell);

struct Sphere {
    Vec3 c;
    float r = 0;
};
// Tight-ish bounding sphere (Ritter + refinement passes).
Sphere boundingSphere(const std::vector<Vtx>& verts);
// Normal cone: axis (×32766) and sin(half-angle) (×32766). Not used by the viewer; kept for format parity.
void normalCone(const NodeMesh& m, int16_t out[4]);
float averageEdgeLength(const NodeMesh& m);

// Serializes coords | uv | normals(int16) | colors | faces(uint16) per the signature (no padding).
void serializeNode(const NodeMesh& m, const nxt::Signature& sig, std::vector<uint8_t>& out);

} // namespace cnxt
