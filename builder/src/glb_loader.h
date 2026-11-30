#pragma once
#include <functional>
#include "obj_loader.h"
#include "platform.h"

namespace cnxt {

struct GlbExtra {
    bool hasRtc = false;
    double rtc[3] = {0, 0, 0};   // CESIUM_RTC center
};

// Loads a binary glTF 2.0 (.glb) file into the same ObjMesh representation the OBJ loader
// produces. Primitives may be KHR_draco_mesh_compression-encoded or plain accessors; textures
// must be embedded (bufferView images). `images[i]` is a view into `keepAlive`'s mapping for
// glTF image i (the caller must keep `keepAlive` open while it uses them). Materials reference
// images through ObjMaterial::map_Kd = "glb:<image index>" (empty when the material has no
// base color texture — the Kd solid-color fallback applies).
// UV convention: `out.texcoords` stores v flipped to bottom-up (1 - v_gltf) so the builder's
// OBJ-convention flip restores glTF's top-down v.
// `onImages` (optional) runs once materials and images are known, before the geometry is decoded.
bool loadGlb(const std::string& path, ObjMesh& out, std::vector<std::pair<const uint8_t*, size_t>>& images,
             GlbExtra& extra, MappedFile& keepAlive, std::string& err, const LogFn& log,
             const std::function<void()>& onImages = {});

} // namespace cnxt
