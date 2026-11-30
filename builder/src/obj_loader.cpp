#include "obj_loader.h"
#include "platform.h"
#include <algorithm>
#include <charconv>
#include <cstring>
#include <unordered_map>

namespace cnxt {
namespace {

inline bool isSpace(char c) { return c == ' ' || c == '\t' || c == '\r'; }

struct Cursor {
    const char* p;
    const char* end;
    void skipSpace() { while (p < end && isSpace(*p)) p++; }
    bool atEnd() const { return p >= end; }
    // token up to whitespace
    std::string token() {
        skipSpace();
        const char* s = p;
        while (p < end && !isSpace(*p)) p++;
        return std::string(s, p);
    }
    std::string rest() {
        skipSpace();
        const char* s = p;
        const char* e = end;
        while (e > s && isSpace(e[-1])) e--;
        p = end;
        return std::string(s, e);
    }
    bool parseFloat(float& out) {
        skipSpace();
        if (p >= end) return false;
#if defined(__cpp_lib_to_chars) && __cpp_lib_to_chars >= 201611L
        auto r = std::from_chars(p, end, out);
        if (r.ec != std::errc() || r.ptr == p) {
            // from_chars does not accept a leading '+'
            if (*p == '+') {
                r = std::from_chars(p + 1, end, out);
                if (r.ec != std::errc() || r.ptr == p + 1) return false;
            } else return false;
        }
        p = r.ptr;
        return true;
#else
        char buf[64];
        const char* s = p;
        while (p < end && !isSpace(*p) && (size_t)(p - s) < sizeof(buf) - 1) p++;
        memcpy(buf, s, p - s);
        buf[p - s] = 0;
        char* e = nullptr;
        out = strtof(buf, &e);
        return e != buf;
#endif
    }
    bool parseInt(long& out) {
        if (p >= end) return false;
        auto r = std::from_chars(p, end, out);
        if (r.ec != std::errc() || r.ptr == p) return false;
        p = r.ptr;
        return true;
    }
};

std::string unquote(std::string s) {
    while (!s.empty() && isSpace(s.back())) s.pop_back();
    if (s.size() >= 2 && ((s.front() == '"' && s.back() == '"') || (s.front() == '\'' && s.back() == '\''))) s = s.substr(1, s.size() - 2);
    return s;
}

std::string normalizeSlashes(std::string s) {
#ifndef _WIN32
    std::replace(s.begin(), s.end(), '\\', '/');
#endif
    return s;
}

// Strips leading "-option args" groups from a map_Kd argument list; returns the filename part.
std::string mapKdFilename(const std::string& args) {
    static const struct { const char* name; int nargs; } opts[] = {
        {"-blendu", 1}, {"-blendv", 1}, {"-bm", 1}, {"-boost", 1}, {"-cc", 1}, {"-clamp", 1},
        {"-imfchan", 1}, {"-mm", 2}, {"-o", 3}, {"-s", 3}, {"-t", 3}, {"-texres", 1}, {"-type", 1},
    };
    Cursor c{args.data(), args.data() + args.size()};
    for (;;) {
        c.skipSpace();
        if (c.atEnd() || *c.p != '-') break;
        const char* save = c.p;
        std::string opt = c.token();
        int nargs = -1;
        for (auto& o : opts) if (opt == o.name) nargs = o.nargs;
        if (nargs < 0) { c.p = save; break; }  // unknown "-..." — treat as start of filename
        // -o/-s/-t may have 1..3 numeric args: consume while numeric
        for (int i = 0; i < nargs; i++) {
            const char* s = c.p;
            float f;
            if (!c.parseFloat(f)) { c.p = s; break; }
        }
    }
    return unquote(c.rest());
}

std::string resolveTexture(const std::string& raw, const std::string& mtlDir, const std::string& objDir) {
    std::string f = normalizeSlashes(raw);
    std::vector<std::string> candidates;
    if (isAbsolutePath(f)) candidates.push_back(f);
    candidates.push_back(joinPath(mtlDir, f));
    candidates.push_back(joinPath(objDir, f));
    candidates.push_back(joinPath(mtlDir, baseName(f)));
    candidates.push_back(joinPath(objDir, baseName(f)));
    for (auto& c : candidates) if (fileExists(c) && !isDirectory(c)) return c;
    return "";
}

bool parseMtl(const std::string& path, const std::string& objDir, ObjMesh& mesh, std::unordered_map<std::string, uint32_t>& byName, std::string& err, const LogFn& log) {
    std::vector<uint8_t> data;
    if (!readWholeFile(path, data, &err)) return false;
    std::string mtlDir = dirName(path);
    const char* p = (const char*)data.data();
    const char* end = p + data.size();
    int current = -1;
    size_t lineNo = 0;
    while (p < end) {
        const char* nl = (const char*)memchr(p, '\n', end - p);
        const char* le = nl ? nl : end;
        lineNo++;
        Cursor c{p, le};
        p = nl ? nl + 1 : end;
        c.skipSpace();
        if (c.atEnd() || *c.p == '#') continue;
        std::string key = c.token();
        if (key == "newmtl") {
            std::string name = c.rest();
            auto it = byName.find(name);
            if (it != byName.end()) {
                current = (int)it->second;
            } else {
                ObjMaterial m;
                m.name = name;
                byName[name] = (uint32_t)mesh.materials.size();
                current = (int)mesh.materials.size();
                mesh.materials.push_back(m);
            }
        } else if (current >= 0 && key == "Kd") {
            ObjMaterial& m = mesh.materials[current];
            float r, g, b;
            if (c.parseFloat(r)) {
                if (!c.parseFloat(g)) g = r;
                if (!c.parseFloat(b)) b = g;
                m.Kd[0] = r; m.Kd[1] = g; m.Kd[2] = b;
            }
        } else if (current >= 0 && key == "map_Kd") {
            ObjMaterial& m = mesh.materials[current];
            m.map_Kd_raw = mapKdFilename(c.rest());
            m.map_Kd = resolveTexture(m.map_Kd_raw, mtlDir, objDir);
            if (m.map_Kd.empty() && log)
                log("warning: " + baseName(path) + ":" + std::to_string(lineNo) + ": texture '" + m.map_Kd_raw + "' for material '" + m.name + "' not found; using solid Kd color");
        }
    }
    return true;
}

} // namespace

bool loadObj(const std::string& path, const std::string& mtl_override, ObjMesh& out, std::string& err, const LogFn& log) {
    out = ObjMesh();
    out.obj_dir = dirName(path);
    MappedFile mf;
    if (!mf.open(path, &err)) return false;

    std::unordered_map<std::string, uint32_t> matByName;
    bool mtlLoaded = false;
    if (!mtl_override.empty()) {
        if (!parseMtl(mtl_override, out.obj_dir, out, matByName, err, log)) return false;
        out.mtl_files.push_back(mtl_override);
        mtlLoaded = true;
    }

    const char* p = (const char*)mf.data();
    const char* end = p + mf.size();
    uint32_t currentMat = NO_INDEX;
    size_t lineNo = 0;
    bool anyColor = false, missingColor = false;
    size_t unknownMaterials = 0;
    std::vector<long> vi, ti, ni;

    auto fail = [&](const std::string& msg) {
        err = baseName(path) + ":" + std::to_string(lineNo) + ": " + msg;
        return false;
    };

    while (p < end) {
        const char* nl = (const char*)memchr(p, '\n', end - p);
        const char* le = nl ? nl : end;
        lineNo++;
        Cursor c{p, le};
        p = nl ? nl + 1 : end;
        c.skipSpace();
        if (c.atEnd() || *c.p == '#') continue;
        char k0 = c.p[0];
        char k1 = (c.p + 1 < le) ? c.p[1] : ' ';
        if (k0 == 'v' && isSpace(k1)) {
            c.p += 1;
            Vec3 v;
            if (!c.parseFloat(v.x) || !c.parseFloat(v.y) || !c.parseFloat(v.z)) return fail("malformed vertex");
            if (!finite(v)) return fail("non-finite vertex coordinate");
            out.positions.push_back(v);
            float r, g, b;
            if (c.parseFloat(r) && c.parseFloat(g) && c.parseFloat(b)) {
                auto q = [](float f) { f = f < 0 ? 0 : (f > 1 ? 1 : f); return (uint8_t)(f * 255.0f + 0.5f); };
                out.colors.push_back(q(r)); out.colors.push_back(q(g)); out.colors.push_back(q(b));
                anyColor = true;
            } else {
                out.colors.push_back(255); out.colors.push_back(255); out.colors.push_back(255);
                missingColor = true;
            }
        } else if (k0 == 'v' && k1 == 't' && (c.p + 2 >= le || isSpace(c.p[2]))) {
            c.p += 2;
            Vec2 t;
            if (!c.parseFloat(t.x) || !c.parseFloat(t.y)) return fail("malformed texture coordinate");
            if (!std::isfinite(t.x) || !std::isfinite(t.y)) return fail("non-finite texture coordinate");
            out.texcoords.push_back(t);
        } else if (k0 == 'v' && k1 == 'n' && (c.p + 2 >= le || isSpace(c.p[2]))) {
            c.p += 2;
            Vec3 n;
            if (!c.parseFloat(n.x) || !c.parseFloat(n.y) || !c.parseFloat(n.z)) return fail("malformed normal");
            if (!finite(n)) n = Vec3(0, 0, 0);
            out.normals.push_back(n);
        } else if (k0 == 'f' && isSpace(k1)) {
            c.p += 1;
            vi.clear(); ti.clear(); ni.clear();
            for (;;) {
                c.skipSpace();
                if (c.atEnd()) break;
                long a = 0, b = -1, d = -1;
                if (!c.parseInt(a)) return fail("malformed face");
                if (c.p < le && *c.p == '/') {
                    c.p++;
                    if (c.p < le && *c.p != '/') { if (!c.parseInt(b)) return fail("malformed face"); }
                    if (c.p < le && *c.p == '/') { c.p++; if (!c.parseInt(d)) return fail("malformed face"); }
                }
                // resolve relative/absolute 1-based indices
                auto resolve = [](long idx, size_t count, bool& ok) -> uint32_t {
                    if (idx == -1 && count == 0) { ok = true; return NO_INDEX; }
                    long r = idx > 0 ? idx - 1 : (long)count + idx;
                    if (r < 0 || (size_t)r >= count) { ok = false; return NO_INDEX; }
                    ok = true;
                    return (uint32_t)r;
                };
                bool ok;
                uint32_t rv = resolve(a, out.positions.size(), ok);
                if (!ok) return fail("vertex index out of range");
                uint32_t rt = NO_INDEX, rn = NO_INDEX;
                if (b != -1) { rt = resolve(b, out.texcoords.size(), ok); if (!ok) return fail("texcoord index out of range"); }
                if (d != -1) { rn = resolve(d, out.normals.size(), ok); if (!ok) return fail("normal index out of range"); }
                vi.push_back(rv); ti.push_back(rt); ni.push_back(rn);
            }
            if (vi.size() < 3) { out.dropped_degenerate++; continue; }
            if (vi.size() > 3) out.polygons_triangulated++;
            for (size_t i = 1; i + 1 < vi.size(); i++) {
                ObjFace f;
                f.v[0] = (uint32_t)vi[0]; f.v[1] = (uint32_t)vi[i]; f.v[2] = (uint32_t)vi[i + 1];
                f.vt[0] = (uint32_t)ti[0]; f.vt[1] = (uint32_t)ti[i]; f.vt[2] = (uint32_t)ti[i + 1];
                f.vn[0] = (uint32_t)ni[0]; f.vn[1] = (uint32_t)ni[i]; f.vn[2] = (uint32_t)ni[i + 1];
                f.material = currentMat;
                if (f.v[0] == f.v[1] || f.v[1] == f.v[2] || f.v[0] == f.v[2]) { out.dropped_degenerate++; continue; }
                out.faces.push_back(f);
            }
        } else {
            std::string key = c.token();
            if (key == "usemtl") {
                std::string name = c.rest();
                auto it = matByName.find(name);
                if (it == matByName.end()) {
                    static const size_t kMaxWarn = 5;
                    size_t unknown = ++unknownMaterials;
                    if (log && unknown <= kMaxWarn) log("warning: " + baseName(path) + ":" + std::to_string(lineNo) + ": unknown material '" + name + "'" + (unknown == kMaxWarn ? " (further unknown materials not reported)" : ""));
                    ObjMaterial m;
                    m.name = name;
                    matByName[name] = (uint32_t)out.materials.size();
                    out.materials.push_back(m);
                    it = matByName.find(name);
                }
                currentMat = it->second;
            } else if (key == "mtllib" && !mtlLoaded) {
                std::string files = c.rest();
                // mtllib may list several files separated by spaces, but names may also contain spaces:
                // try the whole string first, then split.
                std::vector<std::string> cand;
                std::string whole = joinPath(out.obj_dir, normalizeSlashes(unquote(files)));
                if (fileExists(whole)) cand.push_back(whole);
                else {
                    Cursor cc{files.data(), files.data() + files.size()};
                    for (;;) { std::string t = cc.token(); if (t.empty()) break; cand.push_back(joinPath(out.obj_dir, normalizeSlashes(t))); }
                }
                for (auto& m : cand) {
                    if (!fileExists(m)) { if (log) log("warning: mtllib '" + baseName(m) + "' not found"); continue; }
                    std::string e2;
                    if (!parseMtl(m, out.obj_dir, out, matByName, e2, log)) { if (log) log("warning: " + e2); continue; }
                    out.mtl_files.push_back(m);
                }
            }
            // o, g, s, l, p, etc. are ignored
        }
    }
    out.has_colors = anyColor && !missingColor;
    if (!out.has_colors) { out.colors.clear(); out.colors.shrink_to_fit(); }
    if (out.faces.empty()) { err = "no triangles found in " + baseName(path); return false; }
    return true;
}

} // namespace cnxt
