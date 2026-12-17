#pragma once

#include <algorithm>

namespace multiplayer {

constexpr float row_position(float first, float spacing, float row) noexcept {
    return first + spacing * row;
}

constexpr float bounded_text_width(float preferred, float x, float anchor, float viewport_width) noexcept {
    if (anchor > 0) preferred = std::min(preferred, x / anchor);
    if (anchor < 1) preferred = std::min(preferred, (viewport_width - x) / (1 - anchor));
    return std::max(0.f, preferred);
}

}