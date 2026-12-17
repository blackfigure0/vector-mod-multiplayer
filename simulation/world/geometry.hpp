#pragma once

#include "vector_math.hpp"

#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace multiplayer::simulation {

using EntityId = std::uint32_t;

struct Segment {
    Vector3 start, end;
    bool operator==(const Segment&) const = default;
};

struct Bounds {
    float x{}, y{}, width{}, height{};
    bool contains(Vector3 point, float epsilon = 0) const;
    bool intersects(const Bounds& other) const;
};

struct QuadGeometry {
    std::array<Vector3, 4> corners;
    Bounds bounds;
    float width{}, left_height{}, right_height{};
    bool trapezoid{};
    bool contains(Vector3 point, bool boundary = false) const;
    Vector3 size(int direction) const;
};

struct EdgeCrossing {
    Vector3 point;
    unsigned side{};
};

enum class DetectorType { vertical, horizontal };

struct DetectorState {
    Segment current, previous, perpendicular;
    Vector3 delta;
    std::optional<EntityId> platform;
    std::vector<EntityId> memberships;
    bool safe{};
    bool operator==(const DetectorState&) const = default;
};

struct DetectorAffiliation {
    std::vector<EdgeCrossing> end_path, start_path, current_line;
    unsigned type{};
    bool hits{};
};

QuadGeometry rectangle_geometry(Vector3 position, float width, float height);
QuadGeometry trapezoid_geometry(Vector3 position, float width, float left_height, float right_height);
Vector3 closest_on_line(Vector3 point, Segment line);
std::optional<Vector3> intersect_segments(Segment first, Segment second);
std::vector<EdgeCrossing> cross_quad(const QuadGeometry& quad, Segment segment);
Vector3 closest_on_edge(const QuadGeometry& quad, Vector3 point, unsigned side);
unsigned nearest_edge(const QuadGeometry& quad, Vector3 point);
std::optional<Segment> push_from_quad(const QuadGeometry& quad, Segment node_history);
void reset_detector(DetectorState& detector, Vector3 point);
void update_detector(DetectorState& detector, Vector3 point);
DetectorAffiliation detector_affiliation(const QuadGeometry& quad, const DetectorState& detector, Vector3 velocity);
int detector_side(const QuadGeometry& quad, const DetectorState& detector,
                  const DetectorAffiliation& affiliation, DetectorType type, int direction);

}