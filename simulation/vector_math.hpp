#pragma once

#include <cmath>

namespace multiplayer::simulation {

struct Vector3 {
    float x{}, y{}, z{};
    bool operator==(const Vector3&) const = default;
};

inline Vector3 operator+(Vector3 a, Vector3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline Vector3 operator-(Vector3 a, Vector3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline Vector3 operator*(Vector3 a, float scale) { return {a.x * scale, a.y * scale, a.z * scale}; }
inline float dot(Vector3 a, Vector3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline bool finite(Vector3 a) { return std::isfinite(a.x) && std::isfinite(a.y) && std::isfinite(a.z); }
inline float length(Vector3 a) { return std::sqrt(a.x * a.x + a.y * a.y + a.z * a.z); }
inline Vector3 midpoint(Vector3 a, Vector3 b) { return a + (b - a) * .5f; }

}