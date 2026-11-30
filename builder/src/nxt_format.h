// NXT binary format (derived from Nexus .nxs). All little-endian; offsets in 256-byte units.
#pragma once
#include <cstdint>
#include <cstddef>

namespace cnxt {
namespace nxt {

constexpr uint32_t MAGIC_NXT = 0x4E787420;   // "Nxt " (Nexus convention: 0x4E787320 = "Nxs ")
constexpr uint32_t MAGIC_NXS = 0x4E787320;
constexpr uint32_t VERSION = 2;   // v2: per-node axis-aligned bounding boxes appended after the texture table
constexpr uint32_t PADDING = 256;

struct Attribute {
    enum Type : uint8_t { NONE = 0, BYTE, UNSIGNED_BYTE, SHORT, UNSIGNED_SHORT, INT, UNSIGNED_INT, FLOAT, DOUBLE };
    uint8_t type = 0;
    uint8_t number = 0;
    int size() const {
        static const uint8_t typesize[] = {0, 1, 1, 2, 2, 4, 4, 4, 8};
        return number * typesize[type];
    }
};

struct Element {
    Attribute attributes[8];
    int size() const { int s = 0; for (auto& a : attributes) s += a.size(); return s; }
};

struct Signature {
    enum VertexComponent { COORD = 0, NORM = 1, COLOR = 2, TEX = 3 };
    enum FaceComponent { INDEX = 0 };
    enum Flags : uint32_t { PTEXTURE = 0x1, MECO = 0x2, CORTO = 0x4, DEEPZOOM = 0x8 };
    Element vertex;
    Element face;
    uint32_t flags = 0;
    bool hasNormals() const { return vertex.attributes[NORM].type != 0; }
    bool hasColors() const { return vertex.attributes[COLOR].type != 0; }
    bool hasTextures() const { return vertex.attributes[TEX].type != 0; }
    bool hasIndex() const { return face.attributes[INDEX].type != 0; }
};

struct Header {
    uint32_t magic = MAGIC_NXT;
    uint32_t version = VERSION;
    uint64_t nvert = 0;
    uint64_t nface = 0;
    Signature signature;
    uint32_t n_nodes = 0;
    uint32_t n_patches = 0;
    uint32_t n_textures = 0;
    float sphere[4] = {0, 0, 0, 0};   // cx, cy, cz, radius
};

struct Node {
    uint32_t offset = 0;      // ×PADDING
    uint16_t nvert = 0;
    uint16_t nface = 0;
    float error = 0;
    int16_t cone[4] = {0, 0, 0, 0};
    float sphere[4] = {0, 0, 0, 0};  // saturated sphere
    float tight_radius = 0;
    uint32_t first_patch = 0;
};

struct Patch {
    uint32_t node = 0;              // child node (sink for leaves)
    uint32_t triangle_offset = 0;   // END index (exclusive) of this patch's triangles
    uint32_t texture = 0xffffffff;
};

struct Texture {
    uint32_t offset = 0xffffffff;   // ×PADDING
    float matrix[16] = {0};
};

// v2: one per node (including the sink, zeroed), written right after the texture table. Axis-aligned
// in model space — the Cesium-3D-Tiles-style bounding volume used for culling and distance instead
// of the node sphere (which remains for compatibility). Saturated: a parent box contains its
// children's boxes so culling a parent can never cull geometry a child would have drawn.
struct NodeBox {
    float min[3] = {0, 0, 0};
    float max[3] = {0, 0, 0};
};

static_assert(sizeof(Attribute) == 2, "Attribute layout");
static_assert(sizeof(Signature) == 36, "Signature layout");
static_assert(sizeof(Header) == 88, "Header layout");
static_assert(sizeof(Node) == 44, "Node layout");
static_assert(sizeof(Patch) == 12, "Patch layout");
static_assert(sizeof(NodeBox) == 24, "NodeBox layout");
static_assert(sizeof(Texture) == 68, "Texture layout");
static_assert(offsetof(Header, signature) == 24 && offsetof(Header, n_nodes) == 60 && offsetof(Header, sphere) == 72, "Header offsets");
static_assert(offsetof(Node, cone) == 12 && offsetof(Node, sphere) == 20 && offsetof(Node, first_patch) == 40, "Node offsets");

inline uint64_t pad(uint64_t s) { return (s + PADDING - 1) / PADDING * PADDING; }

} // namespace nxt
} // namespace cnxt
