#pragma once

#include <algorithm>

namespace multiplayer {

constexpr double pose_ease(double progress) noexcept {
    const auto weight = std::clamp(progress, 0., 1.);
    return weight * weight * (3. - 2. * weight);
}

}