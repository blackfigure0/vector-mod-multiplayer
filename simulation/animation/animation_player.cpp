#include "animation_player.hpp"

#include <algorithm>
#include <stdexcept>

namespace multiplayer::simulation {
namespace {

constexpr std::size_t lead_frames = 2;

void offset_points(std::span<Vector3> points, Vector3 shift) {
    for (auto& point : points) point = point + shift;
}

struct CurveWeights {
    double left, center, right;

    Vector3 sample(Vector3 a, Vector3 b, Vector3 c) const {
        const auto blend = [&](float x, float y, float z) {
            return static_cast<float>(x * left + y * center + z * right);
        };
        return {blend(a.x, b.x, c.x), blend(a.y, b.y, c.y), blend(a.z, b.z, c.z)};
    }
};

CurveWeights weights(float phase) {
    const double t = phase;
    const double remaining = 1. - t;
    return {remaining * remaining, 2. * t * remaining, t * t};
}

bool refill(MovePlaybackState& player, float rate, std::uint32_t subdivisions) {
    if (player.frame_cursor + lead_frames == player.frames.size()) return false;
    if (!(rate > 0 && rate <= 100) || subdivisions > 1000)
        throw std::invalid_argument("Invalid move sampling rate");
    player.middle_frames = static_cast<std::uint32_t>(rate * std::max(1u, subdivisions));
    if (player.frames.size() <= lead_frames || player.frame_cursor >= player.frames.size() - lead_frames)
        throw std::invalid_argument("Invalid animation curve cursor");

    const auto window = std::span(player.frames).subspan(static_cast<std::size_t>(player.frame_cursor), 3);
    const auto count = player.middle_frames + 1;
    player.buffer.resize(count);
    for (unsigned i = 0; i < count; ++i) {
        const auto basis = weights(static_cast<float>(i + 1) / static_cast<float>(count));
        auto& pose = player.buffer[i];
        pose.resize(window.front().size());
        for (std::size_t joint = 0; joint < pose.size(); ++joint) {
            const auto center = window[1][joint];
            pose[joint] = basis.sample(midpoint(window.front()[joint], center), center,
                                       midpoint(center, window.back()[joint]));
        }
    }
    player.buffer_cursor = 0;
    ++player.frame_cursor;
    return true;
}

void seed_inertia(std::span<AnimationFrame> lead, const SkeletonState& body, std::uint32_t middle, float prior_rate) {
    const auto scale = [duration = .5 * (middle + 1) / prior_rate](float speed) { return static_cast<float>(duration * speed); };
    for (std::size_t i = 0; i < body.nodes.size(); ++i) {
        const auto [position, last] = body.nodes[i];
        const auto speed = position - last;
        const Vector3 half_step{scale(speed.x), scale(speed.y), scale(speed.z)};
        lead.front()[i] = position - half_step;
        lead.back()[i] = position + half_step;
    }
}

struct Trajectory {
    Vector3 position, speed;

    void advance(MovePlaybackState& player, AnimationFrame& pose, Vector3 gravity) {
        position = position + speed;
        speed = speed + gravity;
        player.target_path.push_back(position);
        player.velocities.push_back(speed);
        offset_points(pose, position - pose[player.pivot]);
    }
};

Trajectory trajectory(const MovePlaybackState& prior, const MoveDefinition& move, Vector3 origin, int facing) {
    if (move.type != 2 || prior.previous_type != 2 || prior.target_path.empty()) {
        auto initial = move.velocity;
        initial.x *= facing;
        return {origin, initial};
    }
    const auto slot = std::max(prior.animation_frame, 1u) - 1;
    if (slot >= prior.target_path.size() || slot >= prior.velocities.size())
        throw std::invalid_argument("Missing inherited move trajectory");
    return {prior.target_path[slot], prior.velocities[slot]};
}

bool needs_exchange(const SkeletonDefinition& rig, const SkeletonState& body, const MovePlaybackState& player) {
    const bool left = player.direction < 0;
    const auto near = rig.find(left ? "NHeel_2" : "NHeel_1");
    const auto far = rig.find(left ? "NHeel_1" : "NHeel_2");
    if (!near || !far) return false;
    const auto& pose = player.frames[lead_frames];
    const bool leading = body.nodes[*near].current.x >= body.nodes[*far].current.x;
    return leading != (pose[*near].x >= pose[*far].x);
}

void exchange_pairs(const SkeletonDefinition& rig, MovePlaybackState& player) {
    auto anchor = rig.nodes[player.pivot].name;
    if (anchor.ends_with('1') || anchor.ends_with('2')) {
        anchor.back() = anchor.back() == '1' ? '2' : '1';
        player.pivot = rig.require(anchor);
    }
    std::vector<std::pair<NodeId, NodeId>> pairs;
    for (NodeId index = 0; index < rig.nodes.size(); ++index) {
        const auto& name = rig.nodes[index].name;
        if (name.ends_with("_1")) pairs.emplace_back(index, rig.require(name.substr(0, name.size() - 1) + '2'));
    }
    for (auto& pose : std::span(player.frames).subspan(lead_frames))
        for (const auto& [a, b] : pairs) std::swap(pose[a], pose[b]);
}

void place_clip(MovePlaybackState& player, const MovePlaybackState& prior, const MoveDefinition& move,
                std::span<const AnimationFrame> source) {
    const auto width = source.front().size();
    for (const auto& pose : source) {
        if (pose.size() != width) throw std::invalid_argument("Inconsistent animation frame width: " + move.name);
        if (!std::ranges::all_of(pose, finite)) throw std::invalid_argument("Non-finite animation frame");
    }
    auto origin = source.front()[player.pivot];
    origin.x *= player.direction;
    const auto shift = player.frames[lead_frames - 1][player.pivot] - origin;
    Trajectory path;
    if (move.binding) {
        path = trajectory(prior, move, origin + shift, player.direction);
        player.target_path.reserve(source.size());
        player.velocities.reserve(source.size());
    }
    for (const auto& pose : source) {
        auto& placed = player.frames.emplace_back();
        placed.reserve(width);
        for (auto point : pose) {
            point.x *= player.direction;
            placed.push_back(point + shift);
        }
        if (move.binding) path.advance(player, placed, move.gravity);
    }
}

}

void start_move(const SkeletonDefinition& definition, SkeletonState& state, MovePlaybackState& playback,
                const MoveDefinition& move, const AnimationClip& clip, bool reverse,
                std::optional<std::uint32_t> first_frame, float prior_rate) {
    if (!(prior_rate > 0.f && prior_rate <= 2.f)) throw std::invalid_argument("Invalid incoming animation rate");
    validate_skeleton(definition, state);
    if (!finite(move.velocity) || !finite(move.gravity)) throw std::invalid_argument("Invalid move physics");
    const auto first = first_frame.value_or(move.first_frame);
    auto limit = clip.frames.size();
    if (move.end_frame && move.end_frame < limit) limit = static_cast<std::size_t>(move.end_frame) + 1;
    if (first >= limit) throw std::invalid_argument("Invalid move frame interval: " + move.name);
    if (playback.direction != 1 && playback.direction != -1) throw std::invalid_argument("Invalid move direction");
    const auto source = std::span(clip.frames).subspan(first, limit - first);
    const auto width = source.front().size();
    if (width < state.nodes.size()) throw std::invalid_argument("Animation requires a different model: " + move.name);

    MovePlaybackState player;
    player.direction = playback.direction * (reverse ? -1 : 1);
    player.pivot = definition.require(move.pivot_node);
    player.move = move.name;
    player.previous_type = move.type;
    player.middle_frames = playback.middle_frames;
    player.first_frame = first;
    player.frames.reserve(lead_frames + source.size());
    player.frames.resize(lead_frames, AnimationFrame(width));
    seed_inertia(player.frames, state, player.middle_frames, prior_rate);
    place_clip(player, playback, move, source);
    if (move.mirror && needs_exchange(definition, state, player)) exchange_pairs(definition, player);
    player.playing = true;
    playback = std::move(player);
    state.ragdoll = false;
}

bool step_move(const SkeletonDefinition& definition, SkeletonState& state, MovePlaybackState& playback,
               const MoveDefinition& move, float slow_mode, float playback_rate) {
    if (!playback.playing) return false;
    if (playback.move != move.name) throw std::invalid_argument("Move definition/state mismatch");
    validate_skeleton(definition, state);
    auto& cursor = playback.buffer_cursor;
    if (cursor > playback.buffer.size()) throw std::invalid_argument("Invalid animation buffer cursor");
    if (!(playback_rate > 0 && playback_rate <= 2.f)) throw std::invalid_argument("Invalid playback rate");
    auto remaining = playback_rate;
    bool advanced = false;
    while (remaining > 0.) {
        if (cursor == playback.buffer.size() && !refill(playback, slow_mode, move.middle_frames)) {
            if (!advanced) {
                playback.playing = false;
                return false;
            }
            if (move.name == "RunForward" && move.binding) {
                const auto stride = move.velocity.x * playback.direction / static_cast<float>(playback.middle_frames + 1);
                for (auto& node : state.nodes) node.current.x += stride * remaining;
            }
            break;
        }
        const auto& pose = playback.buffer[static_cast<std::size_t>(cursor)];
        if (pose.size() < state.nodes.size()) throw std::invalid_argument("Move buffer size mismatch");
        const auto interval = 1.f - playback.sample_fraction;
        const auto complete = remaining >= interval;
        const auto blend = std::min(1.f, remaining / interval);
        auto target = pose.begin();
        for (auto& node : state.nodes) {
            if (!advanced) node.previous = node.current;
            node.current = complete ? *target : node.current + (*target - node.current) * blend;
            ++target;
        }
        advanced = true;
        if (!complete) {
            playback.sample_fraction += remaining;
            break;
        }
        remaining -= interval;
        playback.sample_fraction = 0.f;
        playback.animation_frame += ++cursor == playback.buffer.size();
    }
    validate_skeleton(definition, state);
    return true;
}

std::uint32_t current_move_frame(const MovePlaybackState& playback) {
    return playback.first_frame + (std::max(2u, playback.animation_frame) - 2);
}

void translate_move(SkeletonState& state, MovePlaybackState& playback, Vector3 displacement) {
    if (!finite(displacement)) throw std::invalid_argument("Invalid move translation");
    if (playback.buffer_cursor > playback.buffer.size()) throw std::invalid_argument("Invalid translated move cursor");
    const auto pending = std::span(playback.buffer).subspan(static_cast<std::size_t>(playback.buffer_cursor));
    for (auto poses : {std::span(playback.frames), pending})
        for (auto& pose : poses) offset_points(pose, displacement);
    offset_points(playback.target_path, displacement);
    for (auto& node : state.nodes) node = {node.current + displacement, node.previous + displacement};
}

}