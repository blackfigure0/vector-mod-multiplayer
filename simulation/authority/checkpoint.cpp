#include "checkpoint.hpp"

#include <json.hpp>

#include <stdexcept>

namespace multiplayer::simulation {
namespace {

nlohmann::json encode_points(const AnimationFrame& points) {
    nlohmann::json encoded = nlohmann::json::array();
    for (const auto point : points) {
        if (!finite(point)) throw std::invalid_argument("Non-finite checkpoint point");
        encoded.push_back({point.x, point.y, point.z});
    }
    return encoded;
}

AnimationFrame decode_points(const nlohmann::json& encoded, std::size_t maximum = 4096) {
    if (!encoded.is_array() || encoded.size() > maximum) throw std::invalid_argument("Invalid checkpoint point count");
    AnimationFrame points;
    for (const auto& value : encoded) {
        if (!value.is_array() || value.size() != 3) throw std::invalid_argument("Invalid checkpoint point");
        Vector3 point{value.at(0).get<float>(), value.at(1).get<float>(), value.at(2).get<float>()};
        if (!finite(point)) throw std::invalid_argument("Non-finite checkpoint point");
        points.push_back(point);
    }
    return points;
}

nlohmann::json encode_frames(const std::vector<AnimationFrame>& frames) {
    nlohmann::json encoded = nlohmann::json::array();
    for (const auto& frame : frames) encoded.push_back(encode_points(frame));
    return encoded;
}

std::vector<AnimationFrame> decode_frames(const nlohmann::json& encoded) {
    if (!encoded.is_array() || encoded.size() > 100'002) throw std::invalid_argument("Invalid checkpoint frame count");
    std::vector<AnimationFrame> frames;
    for (const auto& frame : encoded) frames.push_back(decode_points(frame));
    return frames;
}

}

void validate_playback_state(const SkeletonDefinition& definition, const MoveDefinition& move, const MovePlaybackState& state) {
    if (state.move != move.name || (state.direction != 1 && state.direction != -1) ||
        state.pivot >= definition.nodes.size() || state.frames.size() < 3 || state.frames.size() > 100'002 ||
        state.frame_cursor > state.frames.size() - 2 || state.buffer_cursor > state.buffer.size() ||
        state.buffer.size() > 100'001 || state.first_frame > 100'000 || state.animation_frame > 100'000 ||
        !(state.sample_fraction >= 0. && state.sample_fraction < 1.) ||
        (state.sample_fraction && state.buffer_cursor == state.buffer.size()) ||
        state.middle_frames > 100'000)
        throw std::invalid_argument("Invalid move checkpoint state");
    const auto width = state.frames.front().size();
    if (width < definition.nodes.size()) throw std::invalid_argument("Checkpoint model mismatch");
    for (const auto* frames : {&state.frames, &state.buffer})
        for (const auto& frame : *frames) {
            if (frame.size() != width) throw std::invalid_argument("Checkpoint frame width mismatch");
            for (const auto point : frame) {
                if (!finite(point)) throw std::invalid_argument("Non-finite checkpoint animation");
            }
        }
    if (state.target_path.size() != state.velocities.size() ||
        (move.binding && state.target_path.size() != state.frames.size() - 2) ||
        (!move.binding && !state.target_path.empty()))
        throw std::invalid_argument("Checkpoint trajectory mismatch");
    for (const auto* points : {&state.target_path, &state.velocities})
        for (const auto point : *points) if (!finite(point)) throw std::invalid_argument("Non-finite checkpoint trajectory");
}

std::string save_playback_checkpoint(const PlaybackCheckpoint& state) {
    AnimationFrame current, previous;
    for (const auto& node : state.skeleton.nodes) {
        current.push_back(node.current);
        previous.push_back(node.previous);
    }
    const auto& p = state.playback;
    return nlohmann::json{{"schema", 1}, {"current", encode_points(current)}, {"previous", encode_points(previous)},
        {"ragdoll", state.skeleton.ragdoll}, {"move", p.move}, {"frames", encode_frames(p.frames)},
        {"buffer", encode_frames(p.buffer)}, {"target_path", encode_points(p.target_path)},
        {"velocities", encode_points(p.velocities)}, {"frame_cursor", p.frame_cursor},
        {"buffer_cursor", p.buffer_cursor}, {"sample_fraction", p.sample_fraction}, {"first_frame", p.first_frame}, {"animation_frame", p.animation_frame},
        {"middle_frames", p.middle_frames}, {"previous_type", p.previous_type}, {"pivot", p.pivot},
        {"direction", p.direction}, {"playing", p.playing}}.dump();
}

PlaybackCheckpoint restore_playback_checkpoint(std::string_view encoded, const SkeletonDefinition& definition,
                                              const MoveDefinition& move) {
    if (encoded.size() > 64 * 1024 * 1024) throw std::invalid_argument("Playback checkpoint too large");
    const auto document = nlohmann::json::parse(encoded);
    if (document.at("schema") != 1) throw std::invalid_argument("Unsupported playback checkpoint schema");
    PlaybackCheckpoint state;
    const auto current = decode_points(document.at("current"));
    const auto previous = decode_points(document.at("previous"));
    if (current.size() != previous.size()) throw std::invalid_argument("Checkpoint node history mismatch");
    for (std::size_t i = 0; i < current.size(); ++i) state.skeleton.nodes.push_back({current[i], previous[i]});
    state.skeleton.ragdoll = document.at("ragdoll");
    auto& p = state.playback;
    p.move = document.at("move");
    p.frames = decode_frames(document.at("frames"));
    p.buffer = decode_frames(document.at("buffer"));
    p.target_path = decode_points(document.at("target_path"), 100'000);
    p.velocities = decode_points(document.at("velocities"), 100'000);
    p.frame_cursor = document.at("frame_cursor");
    p.buffer_cursor = document.at("buffer_cursor");
    p.sample_fraction = document.value("sample_fraction", 0.f);
    p.first_frame = document.at("first_frame");
    p.animation_frame = document.at("animation_frame");
    p.middle_frames = document.at("middle_frames");
    p.previous_type = document.at("previous_type");
    p.pivot = document.at("pivot");
    p.direction = document.at("direction");
    p.playing = document.at("playing");
    validate_skeleton(definition, state.skeleton);
    validate_playback_state(definition, move, p);
    return state;
}

}