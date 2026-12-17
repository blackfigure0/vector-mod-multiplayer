#pragma once

#include "animation/animation_player.hpp"

#include <string>
#include <string_view>

namespace multiplayer::simulation {

void validate_playback_state(const SkeletonDefinition& definition, const MoveDefinition& move,
                             const MovePlaybackState& state);

struct PlaybackCheckpoint {
    SkeletonState skeleton;
    MovePlaybackState playback;
    bool operator==(const PlaybackCheckpoint&) const = default;
};

std::string save_playback_checkpoint(const PlaybackCheckpoint& state);
PlaybackCheckpoint restore_playback_checkpoint(std::string_view encoded, const SkeletonDefinition& definition,
                                              const MoveDefinition& move);

}