#include "partition.h"
#include <algorithm>
#include <cmath>

namespace cnxt {
namespace {

struct Frame {
    Vec3 axis[3];
};

Frame frameForLevel(int level) {
    Frame f;
    if (level % 2 == 0) {
        f.axis[0] = Vec3(1, 0, 0); f.axis[1] = Vec3(0, 1, 0); f.axis[2] = Vec3(0, 0, 1);
    } else {
        const float s = 0.70710678f;
        f.axis[0] = Vec3(s, s, 0); f.axis[1] = Vec3(-s, s, 0); f.axis[2] = Vec3(0, 0, 1);
    }
    return f;
}

struct Splitter {
    const std::vector<Tri>& tris;
    const PartitionParams& p;
    const std::function<double(const Tri&)>& texels;
    const std::function<size_t(const std::vector<uint32_t>&)>& weldCount;
    std::vector<Cell>& cells;
    std::vector<Vec3> centroid;   // projected into the level frame
    std::vector<double> tex;      // per triangle texel count
    std::string err;

    bool leafOk(const std::vector<uint32_t>& c) {
        if (c.size() > p.max_faces) return false;
        double t = 0;
        for (uint32_t i : c) t += tex[i];
        if (t > (double)p.max_texels) return false;
        if (c.size() > 4000 && weldCount && weldCount(c) > p.max_vertices) return false;
        return true;
    }

    // Returns false if the cell cannot be split (all centroids coincide).
    bool split(std::vector<uint32_t>& c, std::vector<uint32_t>& a, std::vector<uint32_t>& b, int depth) {
        Box3 box;
        for (uint32_t i : c) box.add(centroid[i]);
        Vec3 s = box.size();
        int axis = 0;
        if (s.y > s.x) axis = 1;
        if (s.z > s[axis]) axis = 2;
        if (s[axis] <= 0) return false;
        // split at the median along `axis`; if the median coincides with an extreme (many identical
        // coordinates), fall back to the midpoint so both sides are non-empty when possible.
        std::vector<uint32_t> tmp(c);
        size_t mid = tmp.size() / 2;
        std::nth_element(tmp.begin(), tmp.begin() + mid, tmp.end(), [&](uint32_t x, uint32_t y) { return centroid[x][axis] < centroid[y][axis]; });
        float pivot = centroid[tmp[mid]][axis];
        a.clear(); b.clear();
        for (uint32_t i : c) (centroid[i][axis] < pivot ? a : b).push_back(i);
        if (a.empty() || b.empty()) {
            float m = (box.min[axis] + box.max[axis]) * 0.5f;
            a.clear(); b.clear();
            for (uint32_t i : c) (centroid[i][axis] < m ? a : b).push_back(i);
            if (a.empty() || b.empty()) return false;
        }
        (void)depth;
        return true;
    }

    bool recurse(std::vector<uint32_t>& c, int depth) {
        if (c.empty()) return true;
        if (leafOk(c)) { cells.push_back(Cell{std::move(c)}); return true; }
        std::vector<uint32_t> a, b;
        bool splittable = depth < 64 && split(c, a, b, depth);
        if (!splittable) {
            // Cannot separate further: accept if it still fits the hard format limits, else fail loudly.
            if (c.size() * 3 < 65535 && (!weldCount || weldCount(c) < 65535)) {
                cells.push_back(Cell{std::move(c)});
                return true;
            }
            err = "cannot partition " + std::to_string(c.size()) + " coincident triangles into a node (exceeds 65535 vertices/faces)";
            return false;
        }
        c.clear(); c.shrink_to_fit();
        return recurse(a, depth + 1) && recurse(b, depth + 1);
    }
};

} // namespace

bool partitionTriangles(const std::vector<Tri>& tris, const PartitionParams& p,
                        const std::function<double(const Tri&)>& texels,
                        const std::function<size_t(const std::vector<uint32_t>&)>& weldCount,
                        std::vector<Cell>& cells, std::string& err) {
    cells.clear();
    if (tris.empty()) return true;
    Splitter s{tris, p, texels, weldCount, cells, {}, {}, {}};
    Frame f = frameForLevel(p.level);
    s.centroid.resize(tris.size());
    s.tex.resize(tris.size());
    for (size_t i = 0; i < tris.size(); i++) {
        const Tri& t = tris[i];
        Vec3 c = (t.v[0].p + t.v[1].p + t.v[2].p) * (1.0f / 3.0f);
        s.centroid[i] = Vec3(dot(c, f.axis[0]), dot(c, f.axis[1]), dot(c, f.axis[2]));
        s.tex[i] = texels ? texels(t) : 0.0;
    }
    std::vector<uint32_t> all(tris.size());
    for (size_t i = 0; i < all.size(); i++) all[i] = (uint32_t)i;
    if (!s.recurse(all, 0)) { err = s.err; return false; }
    return true;
}

} // namespace cnxt
