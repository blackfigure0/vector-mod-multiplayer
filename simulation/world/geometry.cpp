#include "geometry.hpp"

#include <algorithm>
#include <limits>
#include <stdexcept>

namespace multiplayer::simulation {
namespace {

Segment edge(const QuadGeometry& quad, unsigned side) {
    return {quad.corners.at(side), quad.corners.at((side + 1) % 4)};
}

float round_detector(float value) { return std::floor(value * 1000.f + .5f) / 1000.f; }

EdgeCrossing nearest_crossing(std::span<const EdgeCrossing> crosses, Vector3 point) {
    if (crosses.empty()) throw std::invalid_argument("Missing detector edge crossing");
    const auto distance = [&](const EdgeCrossing& hit) {
        const auto gap = length(hit.point - point);
        return std::isfinite(gap) ? gap : std::numeric_limits<float>::infinity();
    };
    const auto nearest = std::ranges::min_element(crosses.rbegin(), crosses.rend(), {}, distance);
    return std::isfinite(distance(*nearest)) ? *nearest : crosses.front();
}

int fallback_side(DetectorType type, int direction) {
    return type == DetectorType::horizontal ? 0 : direction == 1 ? 3 : 1;
}

}

bool Bounds::contains(Vector3 point, float epsilon) const {
    return point.x >= x - epsilon && point.x <= x + width + epsilon &&
           point.y >= y - epsilon && point.y <= y + height + epsilon;
}

bool Bounds::intersects(const Bounds& other) const {
    return !(x + width < other.x || other.x + other.width < x ||
             y + height < other.y || other.y + other.height < y);
}

bool QuadGeometry::contains(Vector3 point, bool boundary) const {
    if (!trapezoid) return bounds.contains(point, .01f);
    const auto signed_area = [&](unsigned origin, unsigned end) {
        const auto offset = point - corners[origin];
        const auto axis = corners[end] - corners[origin];
        return offset.y * axis.x - offset.x * axis.y;
    };
    const auto between = [boundary](float a, float b) {
        return boundary ? a * b <= 0 : a * b < 0;
    };
    return between(signed_area(0, 1), signed_area(3, 2)) &&
           between(signed_area(3, 0), signed_area(2, 1));
}

Vector3 QuadGeometry::size(int direction) const {
    return {width, direction <= 0 ? right_height : left_height, 0};
}

QuadGeometry trapezoid_geometry(Vector3 position, float width, float left_height, float right_height) {
    if (!finite(position) || !std::isfinite(width) || !std::isfinite(left_height) || !std::isfinite(right_height) ||
        width <= 0 || left_height < 0 || right_height < 0 || std::max(left_height, right_height) <= 0)
        throw std::invalid_argument("Invalid world quad dimensions");
    position.z = 0;
    QuadGeometry result;
    result.corners = {position, position + Vector3{width, left_height - right_height, 0},
                      position + Vector3{width, left_height, 0}, position + Vector3{0, left_height, 0}};
    result.bounds = {position.x, std::min(result.corners[0].y, result.corners[1].y),
                     width, std::max(left_height, right_height)};
    result.width = width;
    result.left_height = left_height;
    result.right_height = right_height;
    result.trapezoid = true;
    return result;
}

QuadGeometry rectangle_geometry(Vector3 position, float width, float height) {
    if (width == 0 || height == 0) {
        if (!finite(position) || !std::isfinite(width) || !std::isfinite(height) || width < 0 || height < 0)
            throw std::invalid_argument("Invalid world rectangle dimensions");
        position.z = 0;
        return {{position, position + Vector3{width, 0, 0}, position + Vector3{width, height, 0},
                 position + Vector3{0, height, 0}}, {position.x, position.y, width, height}, width, height, height, false};
    }
    auto result = trapezoid_geometry(position, width, height, height);
    result.trapezoid = false;
    return result;
}

Vector3 closest_on_line(Vector3 point, Segment line) {
    const auto direction = line.end - line.start;
    const auto squared = dot(direction, direction);
    const auto projection = squared == 0 ? 0.f : dot(point - line.start, direction) / squared;
    return line.start + direction * projection;
}

namespace {

float determinant(Vector3 u, Vector3 v) {
    return u.x * v.y - u.y * v.x;
}

Vector3 planar(Vector3 point) {
    return {point.x, point.y, 0};
}

bool touches(const QuadGeometry& shape, Vector3 endpoint) {
    return shape.contains({round_detector(endpoint.x), round_detector(endpoint.y), endpoint.z}, true);
}

enum Contact : unsigned { none, both_paths, end_path, start_path, across, start_inside, end_inside };

unsigned classify(const DetectorAffiliation& contact, bool start, bool end) {
    constexpr Contact sweep[] = {none, start_path, end_path, both_paths};
    const auto paths = unsigned(!contact.start_path.empty()) + 2u * unsigned(!contact.end_path.empty());
    if (paths) return sweep[paths];
    if (!contact.current_line.empty()) return across;
    return start ? start_inside : end ? end_inside : none;
}

int boundary_side(const Bounds& bounds, Vector3 point, int fallback) {
    const std::array gaps{point.y - bounds.y, point.x - (bounds.x + bounds.width),
                          point.y - (bounds.y + bounds.height), point.x - bounds.x};
    for (const int side : {3, 1, 0, 2})
        if (std::abs(gaps[side]) <= .01f) return side;
    return fallback;
}

}

std::optional<Vector3> intersect_segments(Segment first, Segment second) {
    const auto along = planar(first.end) - planar(first.start);
    const auto back = planar(second.start) - planar(second.end);
    const auto offset = planar(second.start) - planar(first.start);
    const float area = determinant(back, along);
    if (!area) return {};
    const auto interior = [](float t) { return t > 0 && t < 1; };
    const float fraction = determinant(back, offset) / area;
    if (!interior(fraction) || !interior(determinant(offset, along) / area)) return {};
    return planar(first.start) + along * fraction;
}

std::vector<EdgeCrossing> cross_quad(const QuadGeometry& quad, Segment segment) {
    std::vector<EdgeCrossing> result;
    for (unsigned side = 0; side < quad.corners.size(); ++side) {
        const auto hit = intersect_segments(segment, edge(quad, side));
        if (hit) result.push_back({*hit, side});
    }
    return result;
}

Vector3 closest_on_edge(const QuadGeometry& quad, Vector3 point, unsigned side) {
    return closest_on_line(point, edge(quad, side));
}

unsigned nearest_edge(const QuadGeometry& quad, Vector3 point) {
    std::array<float, 4> gaps;
    for (unsigned side = 0; side < gaps.size(); ++side) {
        const float gap = length(closest_on_edge(quad, point, side) - point);
        gaps[side] = std::isfinite(gap) ? gap : std::numeric_limits<float>::max();
    }
    return static_cast<unsigned>(std::ranges::min_element(gaps) - gaps.begin());
}

std::optional<Segment> push_from_quad(const QuadGeometry& quad, Segment node_history) {
    if (!quad.contains(node_history.start)) return {};
    const Vector3 origin = planar(node_history.end);
    const Vector3 destination = planar(node_history.start);
    const Segment surface = edge(quad, nearest_edge(quad, origin));
    const auto impact = [&] {
        for (unsigned side = 0; side < quad.corners.size(); ++side)
            if (auto hit = intersect_segments({origin, destination}, edge(quad, side))) return *hit;
        return closest_on_line(origin, surface);
    }();
    const auto foot = closest_on_line(destination, surface);
    const auto tangent = impact - foot;
    const float travel = length(tangent);
    constexpr double drag = .2f;
    const double resistance = drag * length(foot - destination);
    if (travel == 0 || resistance >= travel) return Segment{impact, impact};
    return Segment{foot + tangent * (1.f / travel) * static_cast<float>(resistance), impact};
}

void reset_detector(DetectorState& detector, Vector3 point) {
    for (auto* line : {&detector.current, &detector.previous, &detector.perpendicular}) *line = {point, point};
}

void update_detector(DetectorState& detector, Vector3 point) {
    const auto center = planar(point);
    const Segment next{center - detector.delta, center + detector.delta};
    const auto old = detector.current;
    detector.perpendicular.start = closest_on_line(next.start, old);
    detector.perpendicular.end = closest_on_line(next.end, {old.end, old.start});
    detector.previous = old;
    detector.current = next;
}

DetectorAffiliation detector_affiliation(const QuadGeometry& quad, const DetectorState& detector, Vector3 velocity) {
    const auto sweep = [&](Vector3 Segment::*endpoint) {
        return cross_quad(quad, {detector.current.*endpoint, detector.previous.*endpoint + velocity});
    };
    const bool start = touches(quad, detector.current.start);
    const bool end = touches(quad, detector.current.end);
    DetectorAffiliation contact{sweep(&Segment::end), sweep(&Segment::start), cross_quad(quad, detector.current)};
    contact.hits = start || end;
    contact.type = classify(contact, start, end);
    return contact;
}

int detector_side(const QuadGeometry& quad, const DetectorState& detector,
                  const DetectorAffiliation& contact, DetectorType type, int direction) {
    const int fallback = fallback_side(type, direction);
    switch (contact.type) {
        case both_paths: {
            const bool shared = std::ranges::any_of(contact.start_path, [&](const EdgeCrossing& hit) {
                return std::ranges::find(contact.end_path, hit.side, &EdgeCrossing::side) != contact.end_path.end();
            });
            return shared ? static_cast<int>(nearest_crossing(contact.end_path, detector.previous.start).side) : fallback;
        }
        case start_path:
        case end_path: {
            const auto endpoint = contact.type == end_path ? &Segment::end : &Segment::start;
            const auto& path = contact.type == end_path ? contact.end_path : contact.start_path;
            const auto normal = cross_quad(quad, {detector.current.*endpoint, detector.perpendicular.*endpoint});
            return static_cast<int>(nearest_crossing(normal.empty() ? path : normal, detector.previous.*endpoint).side);
        }
        case start_inside:
        case end_inside:
            if (type == DetectorType::horizontal) return 0;
            return boundary_side(quad.bounds, contact.type == start_inside ? detector.current.start : detector.current.end, fallback);
        case across: return fallback;
        default: return -1;
    }
}

}