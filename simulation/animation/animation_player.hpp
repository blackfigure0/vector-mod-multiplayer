#pragma once

#include "animation_clip.hpp"
#include "skeleton.hpp"

namespace multiplayer::simulation {

struct MoveDefinition {
    std::string name, pivot_node, file_name;
    std::uint32_t first_frame{}, end_frame{}, middle_frames{2}, type{1};
    bool binding{}, mirror{true};
    Vector3 velocity, gravity;
};

struct MovePlaybackState {
    std::string move;
    std::vector<AnimationFrame> frames, buffer;
    std::vector<Vector3> target_path, velocities;
    std::uint64_t frame_cursor{}, buffer_cursor{};
    std::uint32_t first_frame{}, animation_frame{}, middle_frames{}, previous_type{};
    float sample_fraction{};
    NodeId pivot{};
    int direction{1};
    bool playing{};
    bool operator==(const MovePlaybackState&) const = default;
};

void start_move(const SkeletonDefinition& skeleton, SkeletonState& state, MovePlaybackState& playback,
                const MoveDefinition& move, const AnimationClip& clip, bool reverse = false,
                std::optional<std::uint32_t> first_frame = std::nullopt, float prior_rate = 1.f);
bool step_move(const SkeletonDefinition& definition, SkeletonState& state, MovePlaybackState& playback,
               const MoveDefinition& move, float slow_mode = 1.f, float playback_rate = 1.f);
std::uint32_t current_move_frame(const MovePlaybackState& playback);
void translate_move(SkeletonState& state, MovePlaybackState& playback, Vector3 displacement);

}