#include "builder.h"
#include "atlas.h"
#include "corto_encode.h"
#include "image_io.h"
#include "node_mesh.h"
#include "normalize.h"
#include "nxt_writer.h"
#include "obj_loader.h"
#include "glb_loader.h"
#include "json.h"
#include "partition.h"
#include "perf.h"
#include "platform.h"
#include "textures.h"
#include "texfill.h"
#include "thread_pool.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstring>
#include <map>
#include <mutex>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>
#include <thread>

namespace cnxt {
namespace {

// ---------------------------------------------------------------- logging

double g_t0 = 0;
int g_verbose = 0;

void logf(int level, const char* fmt, ...) {
    if (level > g_verbose) return;
    char buf[2048];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    fprintf(stderr, "[%7.2fs] %s\n", nowSeconds() - g_t0, buf);
    fflush(stderr);
}

bool g_progress = false;
std::mutex g_progressMutex;
int g_progressLast = -1;

void progress(double p) {
    if (!g_progress) return;
    int v = std::min(100, std::max(0, (int)p));
    std::lock_guard<std::mutex> lk(g_progressMutex);
    if (v <= g_progressLast) return;
    g_progressLast = v;
    printf("%d%%\n", v);
    fflush(stdout);
}

struct BuildError : std::runtime_error {
    explicit BuildError(const std::string& m) : std::runtime_error(m) {}
};

// ---------------------------------------------------------------- position hashing

struct PosKey {
    float x, y, z;
    bool operator==(const PosKey& o) const { return x == o.x && y == o.y && z == o.z; }
};
struct PosHash {
    size_t operator()(const PosKey& k) const {
        uint32_t a, b, c;
        memcpy(&a, &k.x, 4); memcpy(&b, &k.y, 4); memcpy(&c, &k.z, 4);
        uint64_t h = a * 0x9E3779B97F4A7C15ULL;
        h ^= (b + 0x7F4A7C15ULL) * 0xC2B2AE3D27D4EB4FULL;
        h ^= (c + 0x165667B1ULL) * 0x165667B19E3779F9ULL;
        return (size_t)(h ^ (h >> 31));
    }
};
inline PosKey posKey(const Vec3& p) { return PosKey{p.x == 0 ? 0.f : p.x, p.y == 0 ? 0.f : p.y, p.z == 0 ? 0.f : p.z}; }

// ---------------------------------------------------------------- per-node record

struct NodeRec {
    nxt::Node node;
    std::vector<nxt::Patch> patches;   // node = creation id of the child (NO_NODE = leaf)
    std::vector<uint8_t> payload, tex;   // raw payload (compressed in write()) and JPEG blob
    AtlasPlan plan;                      // atlas layout, rendered into `tex` by renderCell
    bool has_tex = false;
    bool empty = true;
    bool compressed = false;           // payload already corto-encoded
    uint64_t rawSize = 0;
    float uv_step = 1.0f / 8192.0f;
    uint32_t atlas_w = 0, atlas_h = 0;
    int level = 0;
    Box3 box;                          // model-space AABB of the node geometry (v2 bounding volume)
};

struct TextureSource {
    std::string path;      // file path; "glb:<image>" marker for embedded GLB images; empty for solid colors
    uint8_t solid[3] = {255, 255, 255};
    ImageInfo info;
    const uint8_t* mem = nullptr;   // embedded image bytes (view into the GLB mapping), else null
    size_t memSize = 0;
};

struct Builder {
    const BuildOptions& o;
    ThreadPool pool;
    ObjMesh obj;
    MappedFile glbFile;                // keeps embedded GLB image/buffer views alive
    std::vector<std::pair<const uint8_t*, size_t>> glbImages;
    GlbExtra glbExtra;
    std::string metadata;              // o.metadata, plus "rtc" merged in for GLB inputs
    std::vector<TextureSource> texSources;
    std::vector<uint32_t> materialTex;     // material -> texture id (NO_TEX)
    uint32_t defaultTex = NO_TEX;          // for faces without material
    bool textured = false;
    nxt::Signature sig;
    Textures tx;
    std::vector<NodeRec> recs;             // creation order
    std::atomic<uint64_t> atlasTexels{0};
    float cortoStep = 0;                   // global corto position step, known once the leaves exist

    static float cortoStepFor(double minErr, double quantization, double fallback) {
        double step = minErr < 1e30 ? quantization * minErr / 2.0 : fallback;
        if (step <= 0) step = fallback;
        return (float)std::pow(2.0, (int)std::log2(step));
    }

    void compressRec(NodeRec& r, float step) {
        if (!o.compress || r.empty || r.compressed) return;
        std::vector<uint32_t> ends;
        for (auto& p : r.patches) ends.push_back(p.triangle_offset);
        CortoParams cpl;
        cpl.coord_step = step;
        cpl.uv_step = r.uv_step;
        std::vector<uint8_t> buf;
        {
            perf::Scope _s(perf::Corto);
            if (!cortoEncodeNode(r.payload.data(), r.node.nvert, r.node.nface, ends, sig, cpl, buf)) throw BuildError("corto encoding failed");
        }
        r.rawSize = r.payload.size();
        r.payload.swap(buf);
        r.compressed = true;
    }
    uint64_t totalInputTexels = 0;

    explicit Builder(const BuildOptions& opt)
        : o(opt), pool(opt.threads ? opt.threads : hardwareThreads()), tx(pool) {}

    // ------------------------------------------------------------ input

    // materials -> textures (dedupe identical paths / colors)
    void setupMaterials() {
        std::string err;
        std::map<std::string, uint32_t> byPath;
        materialTex.assign(obj.materials.size(), NO_TEX);
        for (auto& m : obj.materials) if (!m.map_Kd.empty()) textured = true;
        if (!textured && !obj.materials.empty()) logf(0, "no material has a usable map_Kd: building an untextured model");
        if (textured) {
            for (size_t i = 0; i < obj.materials.size(); i++) {
                const ObjMaterial& m = obj.materials[i];
                if (m.map_Kd.empty()) { materialTex[i] = solidTex(m.Kd); continue; }
                auto it = byPath.find(m.map_Kd);
                if (it != byPath.end()) { materialTex[i] = it->second; continue; }
                TextureSource ts;
                ts.path = m.map_Kd;
                if (m.map_Kd.compare(0, 4, "glb:") == 0) {
                    size_t imgIdx = (size_t)strtoull(m.map_Kd.c_str() + 4, nullptr, 10);
                    if (imgIdx >= glbImages.size() || !glbImages[imgIdx].first) throw BuildError("invalid embedded image reference " + m.map_Kd);
                    ts.mem = glbImages[imgIdx].first;
                    ts.memSize = glbImages[imgIdx].second;
                    if (!probeImageMemory(ts.mem, ts.memSize, ts.info, err, m.map_Kd)) throw BuildError(err);
                } else {
                    if (!probeImage(m.map_Kd, ts.info, err)) throw BuildError(err);
                }
                if (ts.info.w == 0 || ts.info.h == 0) throw BuildError("empty texture " + m.map_Kd);
                texSources.push_back(ts);
                byPath[m.map_Kd] = (uint32_t)texSources.size() - 1;
                materialTex[i] = byPath[m.map_Kd];
            }
        }
    }

    std::map<uint32_t, uint32_t> byColor;
    uint32_t solidTex(const float* kd) {
        uint8_t c[3];
        for (int i = 0; i < 3; i++) { float v = kd[i] < 0 ? 0 : (kd[i] > 1 ? 1 : kd[i]); c[i] = (uint8_t)(v * 255.f + 0.5f); }
        uint32_t key = (c[0] << 16) | (c[1] << 8) | c[2];
        auto it = byColor.find(key);
        if (it != byColor.end()) return it->second;
        TextureSource ts;
        memcpy(ts.solid, c, 3);
        ts.info.w = ts.info.h = 8; ts.info.channels = 3; ts.info.type = PixelType::U8;
        texSources.push_back(ts);
        byColor[key] = (uint32_t)texSources.size() - 1;
        return (uint32_t)texSources.size() - 1;
    }

    // Texture decoding runs on the pool from a helper thread, overlapping geometry loading; the main
    // thread joins it before its own first use of the pool.
    std::thread texThread;
    std::atomic<bool> texDone{false};
    std::exception_ptr texError;
    size_t texStarted = 0;
    double texT0 = 0;
    void startTextures() {
        if (!textured) return;
        texT0 = nowSeconds();
        texSources.reserve(texSources.size() + 1);   // a default texture may still be appended; no reallocation
        std::vector<std::pair<uint32_t, uint32_t>> sizes;
        for (auto& ts : texSources) sizes.push_back({ts.info.w, ts.info.h});
        tx.init(sizes, std::sqrt((double)o.scaling), o.jpeg_quality);   // Nexus: atlas.scale = sqrt(scaling)
        texStarted = texSources.size();
        texThread = std::thread([this] {
            try { loadTextures(texStarted); } catch (...) { texError = std::current_exception(); }
            texDone = true;
        });
    }
    bool texJoined = false;
    void joinTextures() {
        if (texThread.joinable()) texThread.join();
        if (texError) { std::exception_ptr e = texError; texError = nullptr; std::rethrow_exception(e); }
        if (!textured || texStarted == 0 || texJoined) return;
        texJoined = true;
        for (size_t i = texStarted; i < texSources.size(); i++) {   // solid textures added after the start
            TextureSource& ts = texSources[i];
            std::vector<uint8_t> rgb(8 * 8 * 3);
            for (size_t k = 0; k < 64; k++) memcpy(&rgb[k * 3], ts.solid, 3);
            tx.addRgb(tx.append(8, 8), 8, 8, rgb.data(), false);
        }
        texStarted = texSources.size();
        for (auto& ts : texSources) totalInputTexels += (uint64_t)ts.info.w * ts.info.h;
        for (auto& ts : texSources) { ts.mem = nullptr; ts.memSize = 0; }
        glbImages.clear();
        glbFile.close();   // the texture store holds everything now
        logf(0, "decoded %zu textures (%.1f Mpixel, %u in the DCT domain, %s in memory) in %.2fs", texSources.size(), totalInputTexels / 1e6, texFast.load(), formatBytes(tx.bytes()).c_str(), nowSeconds() - texT0);
    }
    ~Builder() { if (texThread.joinable()) texThread.join(); }

    void loadInput() {
        std::string err;
        double t = nowSeconds();
        const bool isGlb = fileExtensionLower(o.input) == "glb";
        auto logLine = [](const std::string& m) { logf(0, "%s", m.c_str()); };
        if (isGlb) {
            // textures start decoding on the pool while this thread decodes the geometry
            if (!loadGlb(o.input, obj, glbImages, glbExtra, glbFile, err, logLine, [&] { setupMaterials(); startTextures(); })) throw BuildError(err);
        } else {
            if (!loadObj(o.input, o.mtl, obj, err, logLine)) throw BuildError(err);
            setupMaterials();
            startTextures();
        }
        mergeRtcMetadata();
        logf(0, "loaded %s: %zu vertices, %zu texcoords, %zu normals, %zu triangles, %zu materials (%.2fs)",
             baseName(o.input).c_str(), obj.positions.size(), obj.texcoords.size(), obj.normals.size(), obj.faces.size(), obj.materials.size(), nowSeconds() - t);
        if (obj.dropped_degenerate) logf(0, "dropped %llu degenerate faces", (unsigned long long)obj.dropped_degenerate);
        if (obj.polygons_triangulated) logf(1, "triangulated %llu polygons", (unsigned long long)obj.polygons_triangulated);

        if (textured) {
            bool anyNoMat = false;
            for (auto& f : obj.faces) if (f.material == NO_INDEX) { anyNoMat = true; break; }
            if (anyNoMat) { const float white[3] = {1, 1, 1}; defaultTex = solidTex(white); }
        }
        // signature
        sig = nxt::Signature();
        sig.vertex.attributes[nxt::Signature::COORD] = {nxt::Attribute::FLOAT, 3};
        if (o.normals) sig.vertex.attributes[nxt::Signature::NORM] = {nxt::Attribute::SHORT, 3};
        if (obj.has_colors) sig.vertex.attributes[nxt::Signature::COLOR] = {nxt::Attribute::BYTE, 4};
        if (textured) sig.vertex.attributes[nxt::Signature::TEX] = {nxt::Attribute::FLOAT, 2};
        sig.face.attributes[nxt::Signature::INDEX] = {nxt::Attribute::UNSIGNED_SHORT, 3};
        if (o.compress) sig.flags |= nxt::Signature::CORTO;
    }

    // The GLB CESIUM_RTC center is surfaced in the NXT metadata as "rtc": [x, y, z], merged into
    // any user-supplied --metadata object (which must not already define "rtc").
    void mergeRtcMetadata() {
        metadata = o.metadata;
        if (!glbExtra.hasRtc) return;
        std::string err;
        JsonValue root;
        if (metadata.empty()) root.type = JsonValue::Type::Object;
        else if (!parseJson(metadata, root, &err)) throw BuildError("--metadata is not valid JSON: " + err);
        if (!root.isObject()) throw BuildError("--metadata must be a JSON object to merge the GLB's CESIUM_RTC \"rtc\" key into it");
        if (root.has("rtc")) throw BuildError("--metadata already has an \"rtc\" key, but the GLB carries a CESIUM_RTC center");
        JsonValue arr;
        arr.type = JsonValue::Type::Array;
        for (int i = 0; i < 3; i++) {
            JsonValue num;
            num.type = JsonValue::Type::Number;
            num.num = glbExtra.rtc[i];
            arr.arr.push_back(num);
        }
        root.obj.emplace_back("rtc", std::move(arr));
        metadata = writeJson(root);
        logf(0, "CESIUM_RTC center [%g, %g, %g] added to metadata as \"rtc\"", glbExtra.rtc[0], glbExtra.rtc[1], glbExtra.rtc[2]);
    }

    // ------------------------------------------------------------ textures -> pyramid level 0

    std::atomic<uint32_t> texFast{0};
    void loadTextures(size_t count) {
        std::vector<ImageInfo> infos;
        for (size_t i = 0; i < count; i++) infos.push_back(texSources[i].info);
        // gltf.py-style global normalization; float images need a pre-pass for their actual range
        NormParams np = computeNormParams(infos, [&](size_t i, double& mn, double& mx) {
            Image img; std::string err;
            const TextureSource& t = texSources[i];
            if (t.mem) { if (!loadImageMemory(t.mem, t.memSize, img, err, t.path)) return false; }
            else if (t.path.empty() || !loadImage(t.path, img, err)) return false;
            imageRange(img, mn, mx);
            logf(1, "float texture %s range [%g, %g]", baseName(texSources[i].path).c_str(), mn, mx);
            return true;
        });
        bool anyNon8 = false;
        for (auto& i : infos) if (i.type != PixelType::U8) anyNon8 = true;
        if (anyNon8) logf(0, "normalizing non-8-bit textures: skip=%d min=%g range=%g", (int)np.skip, np.min_value, np.value_range);

        // largest first: the big decodes start early and the small ones fill the gaps
        std::vector<size_t> order(count);
        for (size_t i = 0; i < order.size(); i++) order[i] = i;
        std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) { return (uint64_t)texSources[a].info.w * texSources[a].info.h > (uint64_t)texSources[b].info.w * texSources[b].info.h; });
        ByteBudget budget(o.memory_mb * 1024ULL * 1024ULL / 2);
        std::atomic<uint32_t> done{0};
        double lastReport = nowSeconds();
        pool.parallelFor(order.size(), [&](size_t oi) {
            const size_t i = order[oi];
            TextureSource& ts = texSources[i];
            std::string err;
            if (ts.path.empty() && !ts.mem) {
                std::vector<uint8_t> rgb(8 * 8 * 3);
                for (size_t k = 0; k < 64; k++) memcpy(&rgb[k * 3], ts.solid, 3);
                tx.addRgb((uint32_t)i, 8, 8, rgb.data(), false);
                return;
            }
            MappedFile mf;
            const uint8_t* data = ts.mem;
            size_t size = ts.memSize;
            if (!data) {
                if (!mf.open(ts.path, &err)) throw BuildError(err);
                data = mf.data(); size = (size_t)mf.size();
            }
            bool isFast = false;
            if (tx.addEncoded((uint32_t)i, data, size, o.fill_background, err, isFast) && isFast) {
                texFast++;
            } else {
                if (!err.empty()) logf(1, "texture %s: %s; decoding to pixels", baseName(ts.path).c_str(), err.c_str());
                err.clear();
                uint64_t need = (uint64_t)ts.info.w * ts.info.h * (ts.info.channels * pixelTypeSize(ts.info.type) + 3 + 3);
                budget.acquire(need);
                try {
                    Image img;
                    {
                        perf::Scope _s(perf::PngDecode);
                        if (!loadImageMemory(data, size, img, err, ts.path)) throw BuildError(err);
                    }
                    std::vector<uint8_t> rgb;
                    { perf::Scope _s(perf::Convert); convertToRGB8(img, np, rgb); }
                    img = Image();
                    if (o.fill_background) fillBlackBackground(rgb.data(), (uint32_t)ts.info.w, (uint32_t)ts.info.h);
                    tx.addRgb((uint32_t)i, (uint32_t)ts.info.w, (uint32_t)ts.info.h, rgb.data(), o.fill_background);
                } catch (...) { budget.release(need); throw; }
                budget.release(need);
            }
            uint32_t d = ++done;
            progress(40.0 * d / count);
            if (nowSeconds() - lastReport > 2.0) { lastReport = nowSeconds(); logf(0, "  textures decoded: %u/%zu", d, count); }
        });
    }

    // ------------------------------------------------------------ level 0 triangles

    std::vector<Tri> buildLevel0() {
        // per-position normals (OBJ vn averaged per position, else area-weighted face normals)
        std::vector<Vec3> pn(obj.positions.size(), Vec3(0, 0, 0));
        bool useVn = o.normals && !obj.normals.empty();
        if (useVn) for (auto& f : obj.faces) for (int k = 0; k < 3; k++) if (f.vn[k] == NO_INDEX) { useVn = false; break; }
        if (o.normals) {
            for (auto& f : obj.faces) {
                if (useVn) {
                    for (int k = 0; k < 3; k++) pn[f.v[k]] += obj.normals[f.vn[k]];
                } else {
                    Vec3 n = cross(obj.positions[f.v[1]] - obj.positions[f.v[0]], obj.positions[f.v[2]] - obj.positions[f.v[0]]);  // area weighted
                    for (int k = 0; k < 3; k++) pn[f.v[k]] += n;
                }
            }
            for (auto& n : pn) n = normalize(n);
        }
        std::vector<Tri> tris(obj.faces.size());
        for (size_t i = 0; i < obj.faces.size(); i++) {
            const ObjFace& f = obj.faces[i];
            Tri& t = tris[i];
            uint32_t tex = NO_TEX;
            if (textured) tex = f.material == NO_INDEX ? defaultTex : materialTex[f.material];
            bool solid = textured && texSources[tex].path.empty();
            for (int k = 0; k < 3; k++) {
                Vtx& v = t.v[k];
                v.p = obj.positions[f.v[k]];
                if (textured && !solid && f.vt[k] != NO_INDEX) { const Vec2& uv = obj.texcoords[f.vt[k]]; v.uv = Vec2(uv.x, 1.0f - uv.y); }
                else v.uv = Vec2(0.5f, 0.5f);
                v.n = o.normals ? pn[f.v[k]] : Vec3(0, 0, 1);
                if (obj.has_colors) { memcpy(v.c, &obj.colors[(size_t)f.v[k] * 3], 3); v.c[3] = 255; }
            }
            t.tex = tex;
            t.node = NO_NODE;
        }
        obj = ObjMesh();   // free
        assignWeldIds(tris);
        return tris;
    }

    // ------------------------------------------------------------ one cell -> one node

    // Geometry, atlas layout and serialized payload of one node (no pixels).
    void planCell(int level, const std::vector<Tri>& tris, const Cell& cell, const uint32_t* parentTag, uint32_t nodeId, NodeRec& rec) {
        rec = NodeRec();
        rec.level = level;
        NodeMesh m;
        { perf::Scope _s(perf::NodeMesh); buildNodeMesh(tris, cell.tris, parentTag, m); }
        if (m.faceCount() == 0) return;
        if (m.verts.size() >= 65535 || m.faceCount() >= 65535)
            throw BuildError("node exceeds 65535 vertices/faces after welding (" + std::to_string(m.verts.size()) + " vertices); lower --faces-per-node");
        rec.empty = false;

        Sphere sph = boundingSphere(m.verts);
        rec.node.sphere[0] = sph.c.x; rec.node.sphere[1] = sph.c.y; rec.node.sphere[2] = sph.c.z; rec.node.sphere[3] = sph.r;
        for (const Vtx& v : m.verts) rec.box.add(v.p);
        rec.node.tight_radius = sph.r;
        rec.node.nvert = (uint16_t)m.verts.size();
        rec.node.nface = (uint16_t)m.faceCount();
        normalCone(m, rec.node.cone);
        rec.patches = m.patches;

        // atlas + texture
        std::string err;
        if (textured) {
            AtlasParams ap;
            ap.level = level; ap.margin = o.margin; ap.min_region = o.atlas_min_region; ap.max_region = o.atlas_max_region;
            // Coarser LODs tolerate stronger JPEG compression: drop 10 quality points per level below
            // the finest, but never below 70 (or below the user's -q when they asked for less than 70).
            ap.quality = std::max(std::min(o.jpeg_quality, 70), o.jpeg_quality - 10 * level);
            // Coarser levels get smaller node atlases (half the dimension per level): level 0 keeps the
            // full-quality settings, deeper levels trade texel density for cheap, cache-friendly textures.
            // Floor at 1024; heavily fragmented coarse nodes whose regions cannot pack that small fall
            // back to the full --max-atlas inside buildAtlas instead of failing the build.
            ap.max_atlas = std::max(o.max_atlas >> level, std::min(o.max_atlas, 1024u));
            ap.max_atlas_hard = o.max_atlas;
            AtlasResult at;
            if (!planAtlas(m, tx, ap, rec.plan, at, err)) throw BuildError("node " + std::to_string(nodeId) + ": " + err);
            rec.node.nvert = (uint16_t)m.verts.size();   // the atlas may split vertices shared across texture regions
            rec.node.error = at.error;
            if (g_verbose > 1) logf(2, "  node %u L%d: %zu faces, %zu verts, atlas %ux%u%s, %u regions, packed %.0f%%, face texels %.2fM (%.0f%% of packed), downscale %d", nodeId, level, m.faceCount(), m.verts.size(), at.w, at.h, at.dct ? " (dct)" : "", at.clusters, 100.0 * at.packedArea / ((double)at.w * at.h), at.faceTexels / 1e6, 100.0 * at.faceTexels / std::max(1.0, at.packedArea), at.downscale);
            rec.atlas_w = at.w; rec.atlas_h = at.h;
            rec.uv_step = 1.0f / (4.0f * (float)std::max(at.w, at.h));
            atlasTexels += (uint64_t)at.w * at.h;
            rec.has_tex = true;
        } else {
            rec.node.error = averageEdgeLength(m);
        }

        { perf::Scope _s(perf::Serialize); serializeNode(m, sig, rec.payload); }
    }

    // Atlas pixels and corto of a planned node.
    void renderCell(NodeRec& rec, uint32_t nodeId) {
        if (rec.empty) return;
        if (rec.has_tex) {
            renderAtlas(tx, rec.plan, rec.tex);
            rec.plan = AtlasPlan();
            if (!o.dump_dir.empty()) writeWholeFile(joinPath(o.dump_dir, "node" + std::to_string(nodeId) + "_L" + std::to_string(rec.level) + ".jpg"), rec.tex.data(), rec.tex.size());
        }
        if (!rec.compressed) rec.rawSize = rec.payload.size();
        compressRec(rec, cortoStep);
    }

    // ------------------------------------------------------------ level loop

    // Texture-only LOD: geometry is never simplified (textures dominate node memory and
    // simplification distorts the mesh), so every level partitions the same triangles and only
    // texture resolution and node granularity change. A level's partition needs nothing but geometry,
    // so all of them are computed first (overlapping the texture decode); every node of every level
    // is then built in one parallel pass. Patch provenance comes from the previous level's partition.
    void buildLevels(std::vector<Tri> tris) {
        std::string err;
        struct Level { std::vector<Cell> cells; uint32_t base = 0; };
        std::vector<Level> levels;
        std::vector<std::vector<uint32_t>> tags;   // tags[L][tri] = node of level L holding the triangle
        uint32_t nodes = 0;
        double t = nowSeconds();
        for (int level = 0;; level++) {
            if (level >= o.max_levels) { logf(0, "reached --max-levels (%d); stopping", o.max_levels); break; }
            PartitionParams pp;
            pp.max_faces = o.faces_per_node; pp.max_texels = o.max_texels; pp.level = level;
            auto texels = [&](const Tri& tr) -> double {
                if (!textured || tr.tex == NO_TEX) return 0.0;
                double w = tx.width(tr.tex, level), h = tx.height(tr.tex, level);
                double ux = (tr.v[1].uv.x - tr.v[0].uv.x) * w, uy = (tr.v[1].uv.y - tr.v[0].uv.y) * h;
                double vx = (tr.v[2].uv.x - tr.v[0].uv.x) * w, vy = (tr.v[2].uv.y - tr.v[0].uv.y) * h;
                return std::fabs(ux * vy - uy * vx) * 0.5;
            };
            auto weld = [&](const std::vector<uint32_t>& c) { return weldedVertexCount(tris, c); };
            // Texture-only termination: the ladder ends when this level's total source texels fit a
            // single node's floor; this level is then built too, as the root level, so roots always
            // carry <= floor face texels whatever the 4x-per-level cadence.
            bool lastLevel = false;
            if (level > 0 && textured) {
                double totalTexels = 0;
                for (const Tri& tr : tris) totalTexels += texels(tr);
                const double floorTexels = o.max_texels / 8.0;
                if (totalTexels <= floorTexels) {
                    lastLevel = true;
                    logf(0, "texture floor reached (%.2f M face texels at level %d <= %.2f M); building it as the root level", totalTexels / 1e6, level, floorTexels / 1e6);
                }
            }
            Level L;
            { perf::Scope _s(perf::Partition); if (!partitionTriangles(tris, pp, texels, weld, L.cells, err)) throw BuildError(err); }
            L.base = nodes;
            nodes += (uint32_t)L.cells.size();
            std::vector<uint32_t> tag(tris.size(), NO_NODE);
            for (size_t ci = 0; ci < L.cells.size(); ci++)
                for (uint32_t ti : L.cells[ci].tris) tag[ti] = L.base + (uint32_t)ci;
            logf(1, "level %d: %zu triangles in %zu nodes", level, tris.size(), L.cells.size());
            const bool stop = lastLevel || L.cells.size() == 1;
            levels.push_back(std::move(L));
            tags.push_back(std::move(tag));
            if (stop) break;
        }
        logf(0, "partitioned %zu levels into %u nodes (%.2fs)", levels.size(), nodes, nowSeconds() - t);

        // Node planning needs geometry and texture sizes only: this thread starts on it while the
        // textures decode, the pool takes the rest afterwards.
        recs.resize(nodes);
        std::vector<std::pair<int, uint32_t>> tasks;   // (level, cell)
        for (size_t l = 0; l < levels.size(); l++)
            for (uint32_t ci = 0; ci < levels[l].cells.size(); ci++) tasks.push_back({(int)l, ci});
        std::atomic<size_t> nextTask{0};
        std::atomic<size_t> planned{0};
        bool reportPlan = false;
        auto planNext = [&]() -> bool {
            const size_t k = nextTask++;
            if (k >= tasks.size()) return false;
            const int l = tasks[k].first;
            const uint32_t ci = tasks[k].second, id = levels[l].base + ci;
            planCell(l, tris, levels[l].cells[ci], l > 0 ? tags[l - 1].data() : nullptr, id, recs[id]);
            const size_t p = ++planned;
            if (reportPlan) progress(45.0 + 15.0 * p / tasks.size());
            return true;
        };
        size_t early = 0;
        while (!texDone && planNext()) early++;
        joinTextures();
        progress(45);
        reportPlan = true;
        t = nowSeconds();
        if (textured) {
            for (size_t l = 1; l < levels.size(); l++) tx.buildLevel((int)l);
            logf(1, "texture levels built (%.2fs)", nowSeconds() - t);
        }
        pool.parallelFor(pool.size(), [&](size_t) { while (planNext()) {} });
        logf(1, "%zu nodes planned while the textures decoded", early);
        logf(0, "planned %u nodes (%.2fs)", nodes, nowSeconds() - t);
    }

    // ------------------------------------------------------------ assembly + write

    void write() {
        // compact creation ids (drop empty records)
        std::vector<uint32_t> compact(recs.size(), NO_NODE);
        std::vector<NodeRec*> live;
        for (size_t i = 0; i < recs.size(); i++) if (!recs[i].empty) { compact[i] = (uint32_t)live.size(); live.push_back(&recs[i]); }
        const uint32_t N = (uint32_t)live.size();
        if (N == 0) throw BuildError("no nodes were produced");
        const uint32_t SINK = N;
        auto finalId = [&](uint32_t creation) -> uint32_t {
            if (creation == NO_NODE) return SINK;
            uint32_t c = compact[creation];
            return c == NO_NODE ? SINK : N - 1 - c;
        };

        NxtOutput out;
        out.header.signature = sig;
        out.nodes.resize(N + 1);
        out.boxes.resize(N + 1);   // sink stays zeroed
        std::vector<NodeRec*> byFinal(N);
        uint32_t ntex = 0;
        for (uint32_t f = 0; f < N; f++) {
            NodeRec& r = *live[N - 1 - f];
            byFinal[f] = &r;
            nxt::Node n = r.node;
            n.first_patch = (uint32_t)out.patches.size();
            uint32_t texIndex = r.has_tex ? ntex++ : 0xffffffffu;
            for (auto& p : r.patches) {
                nxt::Patch q = p;
                q.node = finalId(p.node);
                q.texture = texIndex;
                out.patches.push_back(q);
            }
            out.nodes[f] = n;
            if (!r.box.empty()) { for (int k = 0; k < 3; k++) { out.boxes[f].min[k] = r.box.min[k]; out.boxes[f].max[k] = r.box.max[k]; } }
            out.header.nvert += n.nvert;
            out.header.nface += n.nface;
        }
        out.n_textures = ntex;
        out.nodes[N] = nxt::Node();
        out.nodes[N].first_patch = (uint32_t)out.patches.size();

        // saturate: parents have larger error than children and spheres contain child spheres
        const float eps = 1.01f;
        for (int64_t f = (int64_t)N - 1; f >= 0; f--) {
            nxt::Node& n = out.nodes[f];
            bool leaf = false;
            for (uint32_t p = n.first_patch; p < out.nodes[f + 1].first_patch; p++) {
                uint32_t child = out.patches[p].node;
                if (child == SINK) { leaf = true; break; }
                const nxt::Node& c = out.nodes[child];
                if (n.error <= c.error) n.error = c.error * eps;
                Vec3 cc(c.sphere[0], c.sphere[1], c.sphere[2]), nc(n.sphere[0], n.sphere[1], n.sphere[2]);
                float dist = length(cc - nc) + c.sphere[3];
                if (dist > n.sphere[3]) n.sphere[3] = dist;
                for (int k = 0; k < 3; k++) {   // a parent box contains its children's boxes
                    if (out.boxes[child].min[k] < out.boxes[f].min[k]) out.boxes[f].min[k] = out.boxes[child].min[k];
                    if (out.boxes[child].max[k] > out.boxes[f].max[k]) out.boxes[f].max[k] = out.boxes[child].max[k];
                }
            }
            if (!leaf) n.sphere[3] *= eps;
        }
        // roots: nodes never referenced as a child
        uint32_t nroots = N;
        for (auto& p : out.patches) if (p.node != SINK && p.node < nroots) nroots = p.node;
        if (nroots == 0) throw BuildError("internal error: no root nodes");
        Vec3 hc(0, 0, 0); float hr = 0;
        for (uint32_t f = 0; f < nroots; f++) {
            nxt::Node& n = out.nodes[f];
            n.error = n.tight_radius;
            Vec3 c(n.sphere[0], n.sphere[1], n.sphere[2]);
            if (f == 0) { hc = c; hr = n.tight_radius; continue; }
            float d = length(c - hc);
            if (d + n.tight_radius <= hr) continue;
            if (d + hr <= n.tight_radius) { hc = c; hr = n.tight_radius; continue; }
            float nr = (d + hr + n.tight_radius) * 0.5f;
            hc = hc + (c - hc) * ((nr - hr) / d);
            hr = nr;
        }
        out.header.sphere[0] = hc.x; out.header.sphere[1] = hc.y; out.header.sphere[2] = hc.z; out.header.sphere[3] = hr;
        out.metadata = metadata;

        // corto: one global quantization step derived from the smallest leaf error (nxsedit rule)
        if (o.compress) {
            // corto: one global quantization step derived from the smallest leaf error (nxsedit rule)
            float minErr = 1e30f;
            for (uint32_t f = 0; f < N; f++) {
                const nxt::Node& n = out.nodes[f];
                bool leaf = n.first_patch < out.patches.size() && out.patches[n.first_patch].node == SINK;
                if (leaf && n.error > 0 && n.error < minErr) minErr = n.error;
            }
            cortoStep = cortoStepFor(minErr, o.coord_quantization, hr / (double)(1 << 20));
            logf(0, "corto quantization step: %g (min leaf error %g)", cortoStep, minErr < 1e30f ? minErr : 0.f);
        }

        // Atlas pixels and corto for every node in file order; each node goes to disk as soon as all
        // nodes before it are done (their sizes fix its offset), overlapping the write with the work.
        std::string err;
        double t = nowSeconds();
        uint64_t rawBytes = 0, compBytes = 0, texBytes = 0;
        NxtWriter writer;
        if (!writer.open(o.output, out, err)) throw BuildError(err);
        std::vector<uint8_t> done(N, 0);
        std::mutex placeMutex;
        uint32_t placed = 0;
        std::atomic<bool> ioError{false};
        pool.parallelFor(N, [&](size_t f) {
            NodeRec& r = *byFinal[f];
            renderCell(r, (uint32_t)(&r - recs.data()));
            struct Job { NodeRec* r; uint64_t payloadAt, texAt; };
            std::vector<Job> jobs;
            {
                std::lock_guard<std::mutex> lk(placeMutex);
                done[f] = 1;
                while (placed < N && done[placed]) {
                    NodeRec& q = *byFinal[placed];
                    Job j{&q, 0, 0};
                    std::string perr;
                    if (!writer.place(placed, q.payload.size(), q.tex.size(), j.payloadAt, j.texAt, perr)) throw BuildError(perr);
                    rawBytes += q.rawSize;
                    compBytes += q.payload.size();
                    texBytes += q.has_tex ? q.tex.size() : 0;
                    jobs.push_back(j);
                    placed++;
                }
                progress(60.0 + 39.0 * placed / N);
            }
            perf::Scope _s(perf::FileWrite);
            for (Job& j : jobs) {
                if (!writer.write(j.r->payload.data(), j.r->payload.size(), j.payloadAt)) ioError = true;
                if (j.r->has_tex && !writer.write(j.r->tex.data(), j.r->tex.size(), j.texAt)) ioError = true;
                std::vector<uint8_t>().swap(j.r->payload);
                std::vector<uint8_t>().swap(j.r->tex);
            }
        });
        if (ioError) throw BuildError("write failed on " + o.output);
        if (!writer.finish(err)) throw BuildError(err);
        if (textured) tx.dropLevel0();
        logf(0, "wrote %s: %u nodes (%u roots), %zu patches, %u textures, %llu vertices, %llu triangles (%.2fs)", o.output.c_str(), N, nroots, out.patches.size(), ntex,
             (unsigned long long)out.header.nvert, (unsigned long long)out.header.nface, nowSeconds() - t);
        logf(0, "geometry %s%s, textures %s (atlas texels %.1f M vs %.1f M input), file %s", formatBytes(compBytes).c_str(),
             o.compress ? (" (raw " + formatBytes(rawBytes) + ")").c_str() : "", formatBytes(texBytes).c_str(), atlasTexels.load() / 1e6, totalInputTexels / 1e6,
             formatBytes((uint64_t)std::max<int64_t>(0, fileSize(o.output))).c_str());
    }

    int run() {
        std::string err;
        logf(0, "cnxt: %u threads", pool.size());
        progress(0);
        loadInput();
        if (!textured) progress(40);
        std::vector<Tri> level0 = buildLevel0();
        buildLevels(std::move(level0));
        write();
        progress(100);
        logf(0, "peak memory %s, total time %s", formatBytes(processPeakRSS()).c_str(), formatSeconds(nowSeconds() - g_t0).c_str());
        if (g_verbose >= 1) {
            for (int ph = 0; ph < perf::COUNT; ph++) {
                double sec = perf::ns[ph].load() / 1e9;
                if (sec >= 0.005) logf(1, "  perf %-18s %6.2f core-s  (%llu calls)", perf::name(ph), sec, (unsigned long long)perf::calls[ph].load());
            }
        }
        return 0;
    }
};

} // namespace

int runBuild(const BuildOptions& o) {
    g_t0 = nowSeconds();
    g_verbose = o.progress ? -1 : o.verbose;
    g_progress = o.progress;
    try {
        Builder b(o);
        return b.run();
    } catch (const std::exception& e) {
        if (g_progress) { fprintf(stderr, "error: %s\n", e.what()); fflush(stderr); }
        else logf(0, "error: %s", e.what());
        return 1;
    }
}

} // namespace cnxt
