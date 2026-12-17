#pragma once

#include "vector_math.hpp"

#include <cstddef>
#include <span>
#include <vector>

namespace multiplayer::simulation {

using AnimationFrame = std::vector<Vector3>;

struct AnimationClip {
    std::vector<AnimationFrame> frames;
};

AnimationClip decode_animation(std::span<const std::byte> bytes);

}