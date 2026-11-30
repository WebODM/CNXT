#include "glb_loader.h"
#include "json.h"
#include <cmath>
#include <cstring>

#include "draco/compression/decode.h"

namespace cnxt {
namespace {

// glTF componentType codes
constexpr int CT_BYTE = 5120, CT_UBYTE = 5121, CT_SHORT = 5122, CT_USHORT = 5123, CT_UINT = 5125, CT_FLOAT = 5126;

size_t componentSize(int ct) {
    switch (ct) {
        case CT_BYTE: case CT_UBYTE: return 1;
        case CT_SHORT: case CT_USHORT: return 2;
        case CT_UINT: case CT_FLOAT: return 4;
        default: return 0;
    }
}

int typeComponents(const std::string& t) {
    if (t == "SCALAR") return 1;
    if (t == "VEC2") return 2;
    if (t == "VEC3") return 3;
    if (t == "VEC4") return 4;
    return 0;
}

// Column-major 4x4, glTF convention.
struct Mat4 {
    double m[16];
    static Mat4 identity() {
        Mat4 r{};
        r.m[0] = r.m[5] = r.m[10] = r.m[15] = 1;
        return r;
    }
    Mat4 operator*(const Mat4& b) const {
        Mat4 r{};
        for (int c = 0; c < 4; c++)
            for (int rw = 0; rw < 4; rw++)
                for (int k = 0; k < 4; k++) r.m[c * 4 + rw] += m[k * 4 + rw] * b.m[c * 4 + k];
        return r;
    }
    bool isIdentity() const {
        for (int i = 0; i < 16; i++)
            if (std::fabs(m[i] - (i % 5 == 0 ? 1.0 : 0.0)) > 1e-12) return false;
        return true;
    }
    Vec3 transformPoint(const Vec3& p) const {
        return Vec3((float)(m[0] * p.x + m[4] * p.y + m[8] * p.z + m[12]),
                    (float)(m[1] * p.x + m[5] * p.y + m[9] * p.z + m[13]),
                    (float)(m[2] * p.x + m[6] * p.y + m[10] * p.z + m[14]));
    }
    Vec3 transformDir(const Vec3& d) const {
        return Vec3((float)(m[0] * d.x + m[4] * d.y + m[8] * d.z),
                    (float)(m[1] * d.x + m[5] * d.y + m[9] * d.z),
                    (float)(m[2] * d.x + m[6] * d.y + m[10] * d.z));
    }
};

Mat4 nodeMatrix(const JsonValue& node) {
    const JsonValue& mj = node.get("matrix");
    if (mj.isArray() && mj.size() == 16) {
        Mat4 r{};
        for (int i = 0; i < 16; i++) r.m[i] = mj.at(i).asDouble();
        return r;
    }
    // T * R * S composition
    double t[3] = {0, 0, 0}, q[4] = {0, 0, 0, 1}, s[3] = {1, 1, 1};
    const JsonValue& tj = node.get("translation");
    const JsonValue& rj = node.get("rotation");
    const JsonValue& sj = node.get("scale");
    for (int i = 0; i < 3 && i < (int)tj.size(); i++) t[i] = tj.at(i).asDouble();
    for (int i = 0; i < 4 && i < (int)rj.size(); i++) q[i] = rj.at(i).asDouble(i == 3 ? 1 : 0);
    for (int i = 0; i < 3 && i < (int)sj.size(); i++) s[i] = sj.at(i).asDouble(1);
    const double x = q[0], y = q[1], z = q[2], w = q[3];
    Mat4 r = Mat4::identity();
    r.m[0] = (1 - 2 * (y * y + z * z)) * s[0]; r.m[1] = (2 * (x * y + z * w)) * s[0]; r.m[2] = (2 * (x * z - y * w)) * s[0];
    r.m[4] = (2 * (x * y - z * w)) * s[1]; r.m[5] = (1 - 2 * (x * x + z * z)) * s[1]; r.m[6] = (2 * (y * z + x * w)) * s[1];
    r.m[8] = (2 * (x * z + y * w)) * s[2]; r.m[9] = (2 * (y * z - x * w)) * s[2]; r.m[10] = (1 - 2 * (x * x + y * y)) * s[2];
    r.m[12] = t[0]; r.m[13] = t[1]; r.m[14] = t[2];
    return r;
}

struct Loader {
    const JsonValue& j;
    const uint8_t* bin;
    size_t binSize;
    ObjMesh& out;
    std::string& err;
    const LogFn& log;
    uint64_t droppedDegenerate = 0;
    uint32_t skippedPrims = 0;

    bool fail(const std::string& msg) {
        if (err.empty()) err = msg;
        return false;
    }

    // Raw view of a bufferView (buffer 0 = the BIN chunk; external buffers are rejected).
    bool bufferView(int64_t idx, const uint8_t*& data, size_t& size, size_t& stride) {
        const JsonValue& bv = j.get("bufferViews").at((size_t)idx);
        if (!bv.isObject()) return fail("invalid bufferView index " + std::to_string(idx));
        if (bv.get("buffer").asInt(0) != 0) return fail("multiple buffers are not supported");
        const JsonValue& buf0 = j.get("buffers").at(0);
        if (buf0.has("uri")) return fail("external buffers are not supported (only self-contained .glb)");
        uint64_t off = (uint64_t)bv.get("byteOffset").asInt(0);
        uint64_t len = (uint64_t)bv.get("byteLength").asInt(0);
        if (off + len > binSize) return fail("bufferView " + std::to_string(idx) + " out of range");
        data = bin + off;
        size = (size_t)len;
        stride = (size_t)bv.get("byteStride").asInt(0);
        return true;
    }

    // Reads accessor `idx` as floats with `comps` components per element into dst (count elements).
    bool readFloatAccessor(int64_t idx, int comps, std::vector<float>& dst, uint32_t& count) {
        const JsonValue& a = j.get("accessors").at((size_t)idx);
        if (!a.isObject()) return fail("invalid accessor index " + std::to_string(idx));
        if (a.has("sparse")) return fail("sparse accessors are not supported");
        if (a.get("componentType").asInt() != CT_FLOAT) return fail("accessor " + std::to_string(idx) + ": only FLOAT attributes are supported");
        if (typeComponents(a.get("type").asString()) != comps) return fail("accessor " + std::to_string(idx) + ": unexpected type " + a.get("type").asString());
        count = (uint32_t)a.get("count").asInt(0);
        const uint8_t* data; size_t size, stride;
        if (!bufferView(a.get("bufferView").asInt(-1), data, size, stride)) return false;
        size_t elem = 4 * (size_t)comps;
        if (stride == 0) stride = elem;
        uint64_t aoff = (uint64_t)a.get("byteOffset").asInt(0);
        if (aoff + (count ? (uint64_t)(count - 1) * stride + elem : 0) > size) return fail("accessor " + std::to_string(idx) + " out of range");
        dst.resize((size_t)count * comps);
        for (uint32_t i = 0; i < count; i++) memcpy(&dst[(size_t)i * comps], data + aoff + (uint64_t)i * stride, elem);
        return true;
    }

    bool readIndexAccessor(int64_t idx, std::vector<uint32_t>& dst) {
        const JsonValue& a = j.get("accessors").at((size_t)idx);
        if (!a.isObject()) return fail("invalid accessor index " + std::to_string(idx));
        if (a.has("sparse")) return fail("sparse accessors are not supported");
        int ct = (int)a.get("componentType").asInt();
        if (ct != CT_UBYTE && ct != CT_USHORT && ct != CT_UINT) return fail("accessor " + std::to_string(idx) + ": unsupported index componentType");
        if (a.get("type").asString() != "SCALAR") return fail("accessor " + std::to_string(idx) + ": indices must be SCALAR");
        uint32_t count = (uint32_t)a.get("count").asInt(0);
        const uint8_t* data; size_t size, stride;
        if (!bufferView(a.get("bufferView").asInt(-1), data, size, stride)) return false;
        size_t elem = componentSize(ct);
        if (stride == 0) stride = elem;
        uint64_t aoff = (uint64_t)a.get("byteOffset").asInt(0);
        if (aoff + (count ? (uint64_t)(count - 1) * stride + elem : 0) > size) return fail("accessor " + std::to_string(idx) + " out of range");
        dst.resize(count);
        for (uint32_t i = 0; i < count; i++) {
            const uint8_t* p = data + aoff + (uint64_t)i * stride;
            dst[i] = ct == CT_UBYTE ? *p : (ct == CT_USHORT ? *(const uint16_t*)p : *(const uint32_t*)p);
        }
        return true;
    }

    // Appends one primitive's geometry (positions/uvs/normals already in primitive-local index
    // space with the given bases) as ObjFaces.
    void appendFaces(const std::vector<uint32_t>& indices, uint32_t vBase, uint32_t vtBase, uint32_t vnBase,
                     bool hasUv, bool hasNormal, uint32_t material,
                     const std::vector<uint32_t>* uvIdx, const std::vector<uint32_t>* nIdx) {
        for (size_t i = 0; i + 2 < indices.size(); i += 3) {
            ObjFace f;
            for (int k = 0; k < 3; k++) {
                uint32_t c = indices[i + k];
                f.v[k] = vBase + c;
                f.vt[k] = hasUv ? vtBase + (uvIdx ? (*uvIdx)[i + k] : c) : NO_INDEX;
                f.vn[k] = hasNormal ? vnBase + (nIdx ? (*nIdx)[i + k] : c) : NO_INDEX;
            }
            f.material = material;
            if (f.v[0] == f.v[1] || f.v[1] == f.v[2] || f.v[0] == f.v[2]) { droppedDegenerate++; continue; }
            out.faces.push_back(f);
        }
    }

    bool appendPositions(const float* p, uint32_t count, const Mat4& xf, bool ident) {
        for (uint32_t i = 0; i < count; i++) {
            Vec3 v(p[i * 3], p[i * 3 + 1], p[i * 3 + 2]);
            if (!ident) v = xf.transformPoint(v);
            if (!std::isfinite(v.x) || !std::isfinite(v.y) || !std::isfinite(v.z)) return fail("non-finite vertex position");
            out.positions.push_back(v);
        }
        return true;
    }

    void appendNormals(const float* p, uint32_t count, const Mat4& xf, bool ident) {
        for (uint32_t i = 0; i < count; i++) {
            Vec3 n(p[i * 3], p[i * 3 + 1], p[i * 3 + 2]);
            if (!ident) n = xf.transformDir(n);
            float l = std::sqrt(n.x * n.x + n.y * n.y + n.z * n.z);
            if (!std::isfinite(l) || l <= 0) n = Vec3(0, 0, 0);
            else { n.x /= l; n.y /= l; n.z /= l; }
            out.normals.push_back(n);
        }
    }

    void appendUvs(const float* p, uint32_t count) {
        // glTF v is top-down; store bottom-up so the builder's OBJ-convention 1-v flip restores it.
        for (uint32_t i = 0; i < count; i++) out.texcoords.push_back(Vec2(p[i * 2], 1.0f - p[i * 2 + 1]));
    }

    bool loadDracoPrimitive(const JsonValue& prim, const JsonValue& ext, const Mat4& xf, bool ident, uint32_t material) {
        const uint8_t* data; size_t size, stride;
        if (!bufferView(ext.get("bufferView").asInt(-1), data, size, stride)) return false;
        draco::DecoderBuffer buf;
        buf.Init((const char*)data, size);
        draco::Decoder dec;
        auto res = dec.DecodeMeshFromBuffer(&buf);
        if (!res.ok()) return fail(std::string("draco decode failed: ") + res.status().error_msg());
        const std::unique_ptr<draco::Mesh> mesh = std::move(res).value();

        const JsonValue& attrs = ext.get("attributes");
        auto attrById = [&](const char* name) -> const draco::PointAttribute* {
            const JsonValue& id = attrs.get(name);
            return id.isNumber() ? mesh->GetAttributeByUniqueId((uint32_t)id.asInt()) : nullptr;
        };
        const draco::PointAttribute* pos = attrById("POSITION");
        const draco::PointAttribute* uv = attrById("TEXCOORD_0");
        const draco::PointAttribute* nrm = attrById("NORMAL");
        if (!pos) return fail("draco primitive has no POSITION attribute");

        uint32_t vBase = (uint32_t)out.positions.size();
        uint32_t vtBase = (uint32_t)out.texcoords.size();
        uint32_t vnBase = (uint32_t)out.normals.size();

        // Attribute value arrays are appended once (draco already welded them); face corners
        // reference them through each attribute's own mapped index, exactly like OBJ v/vt/vn.
        std::vector<float> vals;
        vals.resize((size_t)pos->size() * 3);
        for (uint32_t i = 0; i < pos->size(); i++) pos->ConvertValue<float, 3>(draco::AttributeValueIndex(i), &vals[(size_t)i * 3]);
        if (!appendPositions(vals.data(), pos->size(), xf, ident)) return false;
        if (uv) {
            vals.resize((size_t)uv->size() * 2);
            for (uint32_t i = 0; i < uv->size(); i++) uv->ConvertValue<float, 2>(draco::AttributeValueIndex(i), &vals[(size_t)i * 2]);
            appendUvs(vals.data(), uv->size());
        }
        if (nrm) {
            vals.resize((size_t)nrm->size() * 3);
            for (uint32_t i = 0; i < nrm->size(); i++) nrm->ConvertValue<float, 3>(draco::AttributeValueIndex(i), &vals[(size_t)i * 3]);
            appendNormals(vals.data(), nrm->size(), xf, ident);
        }

        std::vector<uint32_t> vIdx, uvIdx, nIdx;
        size_t corners = (size_t)mesh->num_faces() * 3;
        vIdx.resize(corners);
        if (uv) uvIdx.resize(corners);
        if (nrm) nIdx.resize(corners);
        for (draco::FaceIndex f(0); f < mesh->num_faces(); f++) {
            const auto& face = mesh->face(f);
            for (int k = 0; k < 3; k++) {
                draco::PointIndex pi = face[k];
                size_t c = (size_t)f.value() * 3 + k;
                vIdx[c] = pos->mapped_index(pi).value();
                if (uv) uvIdx[c] = uv->mapped_index(pi).value();
                if (nrm) nIdx[c] = nrm->mapped_index(pi).value();
            }
        }
        appendFaces(vIdx, vBase, vtBase, vnBase, uv != nullptr, nrm != nullptr, material, uv ? &uvIdx : nullptr, nrm ? &nIdx : nullptr);
        (void)prim;
        return true;
    }

    bool loadPlainPrimitive(const JsonValue& prim, const Mat4& xf, bool ident, uint32_t material) {
        const JsonValue& attrs = prim.get("attributes");
        std::vector<float> vals;
        uint32_t nv = 0, count = 0;
        uint32_t vBase = (uint32_t)out.positions.size();
        uint32_t vtBase = (uint32_t)out.texcoords.size();
        uint32_t vnBase = (uint32_t)out.normals.size();
        if (!attrs.has("POSITION")) return fail("primitive has no POSITION attribute");
        if (!readFloatAccessor(attrs.get("POSITION").asInt(), 3, vals, nv)) return false;
        if (!appendPositions(vals.data(), nv, xf, ident)) return false;
        bool hasUv = attrs.has("TEXCOORD_0"), hasNormal = attrs.has("NORMAL");
        if (hasUv) {
            if (!readFloatAccessor(attrs.get("TEXCOORD_0").asInt(), 2, vals, count)) return false;
            if (count != nv) return fail("TEXCOORD_0 count does not match POSITION");
            appendUvs(vals.data(), count);
        }
        if (hasNormal) {
            if (!readFloatAccessor(attrs.get("NORMAL").asInt(), 3, vals, count)) return false;
            if (count != nv) return fail("NORMAL count does not match POSITION");
            appendNormals(vals.data(), count, xf, ident);
        }
        std::vector<uint32_t> indices;
        if (prim.has("indices")) {
            if (!readIndexAccessor(prim.get("indices").asInt(), indices)) return false;
            for (uint32_t i : indices)
                if (i >= nv) return fail("primitive index out of range");
        } else {
            indices.resize(nv);
            for (uint32_t i = 0; i < nv; i++) indices[i] = i;
        }
        appendFaces(indices, vBase, vtBase, vnBase, hasUv, hasNormal, material, nullptr, nullptr);
        return true;
    }

    bool loadMesh(int64_t meshIdx, const Mat4& xf) {
        const JsonValue& mesh = j.get("meshes").at((size_t)meshIdx);
        if (!mesh.isObject()) return fail("invalid mesh index " + std::to_string(meshIdx));
        bool ident = xf.isIdentity();
        for (size_t pi = 0; pi < mesh.get("primitives").size(); pi++) {
            const JsonValue& prim = mesh.get("primitives").at(pi);
            if (prim.get("mode").asInt(4) != 4) { skippedPrims++; continue; }   // triangles only
            uint32_t material = prim.has("material") ? (uint32_t)prim.get("material").asInt() : NO_INDEX;
            if (material != NO_INDEX && material >= out.materials.size()) return fail("primitive references invalid material");
            const JsonValue& draco = prim.get("extensions").get("KHR_draco_mesh_compression");
            if (draco.isObject()) {
                if (!loadDracoPrimitive(prim, draco, xf, ident, material)) return false;
            } else {
                if (!loadPlainPrimitive(prim, xf, ident, material)) return false;
            }
        }
        return true;
    }

    bool loadNode(int64_t nodeIdx, const Mat4& parent, int depth) {
        if (depth > 1024) return fail("node hierarchy too deep");
        const JsonValue& node = j.get("nodes").at((size_t)nodeIdx);
        if (!node.isObject()) return fail("invalid node index " + std::to_string(nodeIdx));
        Mat4 xf = parent * nodeMatrix(node);
        if (node.has("mesh") && !loadMesh(node.get("mesh").asInt(), xf)) return false;
        const JsonValue& children = node.get("children");
        for (size_t i = 0; i < children.size(); i++)
            if (!loadNode(children.at(i).asInt(), xf, depth + 1)) return false;
        return true;
    }
};

} // namespace

bool loadGlb(const std::string& path, ObjMesh& out, std::vector<std::pair<const uint8_t*, size_t>>& images,
             GlbExtra& extra, MappedFile& keepAlive, std::string& err, const LogFn& log, const std::function<void()>& onImages) {
    if (!keepAlive.open(path, &err)) return false;
    const uint8_t* d = keepAlive.data();
    uint64_t n = keepAlive.size();
    if (n < 12 || memcmp(d, "glTF", 4) != 0) { err = "not a binary glTF file: " + path; return false; }
    uint32_t version, total;
    memcpy(&version, d + 4, 4);
    memcpy(&total, d + 8, 4);
    if (version != 2) { err = "unsupported glTF container version " + std::to_string(version) + " (only binary glTF 2.0 is supported)"; return false; }
    if (total > n) { err = "truncated GLB (header length exceeds file size)"; return false; }

    std::string json;
    const uint8_t* bin = nullptr;
    uint64_t binSize = 0;
    for (uint64_t off = 12; off + 8 <= total;) {
        uint32_t clen, ctype;
        memcpy(&clen, d + off, 4);
        memcpy(&ctype, d + off + 4, 4);
        if (off + 8 + clen > total) { err = "truncated GLB chunk"; return false; }
        if (ctype == 0x4E4F534A) json.assign((const char*)d + off + 8, clen);        // 'JSON'
        else if (ctype == 0x004E4942) { bin = d + off + 8; binSize = clen; }         // 'BIN'
        off += 8 + clen;
    }
    if (json.empty()) { err = "GLB has no JSON chunk"; return false; }

    JsonValue j;
    if (!parseJson(json, j, &err)) { err = "invalid glTF JSON: " + err; return false; }

    // CESIUM_RTC
    const JsonValue& rtc = j.get("extensions").get("CESIUM_RTC").get("center");
    if (rtc.isArray() && rtc.size() == 3) {
        extra.hasRtc = true;
        for (int i = 0; i < 3; i++) extra.rtc[i] = rtc.at(i).asDouble();
    }

    // Unsupported required extensions (KHR_draco_mesh_compression is handled).
    const JsonValue& required = j.get("extensionsRequired");
    for (size_t i = 0; i < required.size(); i++) {
        const std::string& name = required.at(i).asString();
        if (name != "KHR_draco_mesh_compression" && name != "CESIUM_RTC" && name != "KHR_materials_unlit")
            log("warning: required glTF extension not supported: " + name);
    }

    // Materials: base color texture -> image index marker, else solid Kd from baseColorFactor.
    const JsonValue& materials = j.get("materials");
    for (size_t i = 0; i < materials.size(); i++) {
        const JsonValue& m = materials.at(i);
        ObjMaterial om;
        om.name = m.get("name").isString() ? m.get("name").asString() : ("material_" + std::to_string(i));
        const JsonValue& pbr = m.get("pbrMetallicRoughness");
        const JsonValue& bct = pbr.get("baseColorTexture");
        const JsonValue& factor = pbr.get("baseColorFactor");
        for (int k = 0; k < 3 && k < (int)factor.size(); k++) om.Kd[k] = (float)factor.at(k).asDouble(1);
        if (bct.isObject()) {
            int64_t texIdx = bct.get("index").asInt();
            int64_t imgIdx = j.get("textures").at((size_t)texIdx).get("source").asInt();
            if (imgIdx >= 0) {
                om.map_Kd = "glb:" + std::to_string(imgIdx);
                om.map_Kd_raw = om.map_Kd;
            }
            if (bct.get("texCoord").asInt(0) != 0) { err = "only TEXCOORD_0 materials are supported"; return false; }
        }
        out.materials.push_back(std::move(om));
    }

    // Embedded images (bufferView-backed). External URI images fall back to the solid color.
    const JsonValue& imgs = j.get("images");
    Loader ld{j, bin, (size_t)binSize, out, err, log};
    for (size_t i = 0; i < imgs.size(); i++) {
        const JsonValue& img = imgs.at(i);
        const uint8_t* data = nullptr;
        size_t size = 0, stride = 0;
        if (img.has("bufferView")) {
            if (!ld.bufferView(img.get("bufferView").asInt(), data, size, stride)) return false;
        } else {
            log("warning: image " + std::to_string(i) + " is not embedded (uri images unsupported); using solid color");
            for (auto& m : out.materials)
                if (m.map_Kd == "glb:" + std::to_string(i)) m.map_Kd.clear();
        }
        images.emplace_back(data, size);
    }

    if (onImages) onImages();

    // Scene traversal (default scene, else all root nodes of scene 0, else all nodes).
    Mat4 ident = Mat4::identity();
    const JsonValue& scenes = j.get("scenes");
    int64_t sceneIdx = j.get("scene").asInt(0);
    const JsonValue& scene = scenes.at((size_t)sceneIdx);
    if (scene.isObject()) {
        const JsonValue& roots = scene.get("nodes");
        for (size_t i = 0; i < roots.size(); i++)
            if (!ld.loadNode(roots.at(i).asInt(), ident, 0)) return false;
    } else {
        for (size_t i = 0; i < j.get("nodes").size(); i++)
            if (!ld.loadNode((int64_t)i, ident, 0)) return false;
    }

    out.dropped_degenerate = ld.droppedDegenerate;
    if (ld.skippedPrims) log("warning: skipped " + std::to_string(ld.skippedPrims) + " non-triangle primitives");
    if (out.positions.empty()) { err = "GLB contains no triangle geometry"; return false; }
    return true;
}

} // namespace cnxt
