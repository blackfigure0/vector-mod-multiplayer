#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

namespace multiplayer {

using HudColor = std::array<float, 4>;

namespace hud_palette {
inline constexpr HudColor background{.025f, .025f, .025f, .85f};
inline constexpr HudColor primary_text{1.f, 1.f, 1.f, 1.f};
inline constexpr HudColor secondary_text{.84f, .84f, .84f, 1.f};
}

struct HudLabel {
    std::string text;
    float x, y, size;
    HudColor color;
    float anchor_x = 0, anchor_y = 1;
    float width = 0, outline = 1;
    std::uint32_t raster = 32;
};

struct HudRectangle {
    float left, top, right, bottom;
    HudColor color;
};

struct HudLayout {
    std::vector<HudLabel> labels;
    std::vector<HudRectangle> rectangles;
};

inline float hud_scale(float width, float height) noexcept {
    constexpr float reference_width = 1024.f;
    constexpr float reference_height = 768.f;
    if (!std::isfinite(width) || !std::isfinite(height) || width < 100 || height < 100) return 0;
    return std::min(width / reference_width, height / reference_height);
}

}