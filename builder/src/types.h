#pragma once
#include <cmath>
#include <cstdint>

namespace cnxt {

struct Vec2 {
    float x = 0, y = 0;
    Vec2() = default;
    Vec2(float a, float b) : x(a), y(b) {}
    Vec2 operator-(const Vec2& o) const { return Vec2(x - o.x, y - o.y); }
    Vec2 operator+(const Vec2& o) const { return Vec2(x + o.x, y + o.y); }
    Vec2 operator*(float s) const { return Vec2(x * s, y * s); }
    bool operator==(const Vec2& o) const { return x == o.x && y == o.y; }
};

struct Vec3 {
    float x = 0, y = 0, z = 0;
    Vec3() = default;
    Vec3(float a, float b, float c) : x(a), y(b), z(c) {}
    Vec3 operator-(const Vec3& o) const { return Vec3(x - o.x, y - o.y, z - o.z); }
    Vec3 operator+(const Vec3& o) const { return Vec3(x + o.x, y + o.y, z + o.z); }
    Vec3 operator*(float s) const { return Vec3(x * s, y * s, z * s); }
    Vec3& operator+=(const Vec3& o) { x += o.x; y += o.y; z += o.z; return *this; }
    bool operator==(const Vec3& o) const { return x == o.x && y == o.y && z == o.z; }
    float operator[](int i) const { return i == 0 ? x : (i == 1 ? y : z); }
    float& operator[](int i) { return i == 0 ? x : (i == 1 ? y : z); }
};

inline float dot(const Vec3& a, const Vec3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline Vec3 cross(const Vec3& a, const Vec3& b) { return Vec3(a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x); }
inline float length(const Vec3& a) { return std::sqrt(dot(a, a)); }
inline float length(const Vec2& a) { return std::sqrt(a.x * a.x + a.y * a.y); }
inline Vec3 normalize(const Vec3& a) { float l = length(a); return l > 0 ? a * (1.0f / l) : Vec3(0, 0, 1); }
inline bool finite(const Vec3& a) { return std::isfinite(a.x) && std::isfinite(a.y) && std::isfinite(a.z); }

struct Box3 {
    Vec3 min{ 1e30f,  1e30f,  1e30f};
    Vec3 max{-1e30f, -1e30f, -1e30f};
    void add(const Vec3& p) {
        if (p.x < min.x) min.x = p.x;
        if (p.y < min.y) min.y = p.y;
        if (p.z < min.z) min.z = p.z;
        if (p.x > max.x) max.x = p.x;
        if (p.y > max.y) max.y = p.y;
        if (p.z > max.z) max.z = p.z;
    }
    bool empty() const { return min.x > max.x; }
    Vec3 size() const { return max - min; }
    Vec3 center() const { return (min + max) * 0.5f; }
};

// A vertex as carried through the multiresolution pipeline.
struct Vtx {
    Vec3 p;
    Vec2 uv;
    Vec3 n;
    uint8_t c[4] = {255, 255, 255, 255};
};

constexpr uint32_t NO_NODE = 0xffffffffu;
constexpr uint32_t NO_TEX = 0xffffffffu;

// A triangle of the current level's "soup": three full vertices, the texture id and the node that produced it.
struct Tri {
    Vtx v[3];
    uint32_t id[3] = {0, 0, 0};   // global welded vertex id per corner (same position, uv and texture)
    uint32_t tex = NO_TEX;
    uint32_t node = NO_NODE;
};

} // namespace cnxt
