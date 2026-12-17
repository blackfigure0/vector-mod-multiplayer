#pragma once

#include "gameplay/round.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <optional>

namespace multiplayer {

struct PlayerOpacitySetting {
    Mode mode;
    std::string_view key;
    int default_percent;
};

inline constexpr std::array player_opacity_settings{
    PlayerOpacitySetting{Mode::free_roam, "free-roam-opacity", 50},
    PlayerOpacitySetting{Mode::one_life, "one-life-opacity", 100},
    PlayerOpacitySetting{Mode::team, "team-opacity", 100},
    PlayerOpacitySetting{Mode::hunter, "hunter-opacity", 100},
    PlayerOpacitySetting{Mode::infection, "infection-opacity", 100}
};

inline constexpr int minimum_player_opacity = 20;
inline constexpr int maximum_player_opacity = 100;
inline constexpr std::string_view nearby_opacity_key = "fade-nearby-players";
inline constexpr std::string_view exclude_pursuers_key = "exclude-pursuers-from-nearby-fade";

struct PlayerOpacity {
    std::array<int, player_opacity_settings.size()> percentages = [] {
        std::array<int, player_opacity_settings.size()> values{};
        for (std::size_t index = 0; index < values.size(); ++index) {
            values[index] = player_opacity_settings[index].default_percent;
        }
        return values;
    }();
    bool fade_nearby = true;
    bool exclude_pursuers = true;

    bool operator==(const PlayerOpacity&) const = default;

    float for_mode(std::string_view mode) const noexcept {
        if (mode == name(Mode::versus)) mode = name(Mode::one_life);
        if (mode.empty()) mode = name(Mode::free_roam);
        for (std::size_t index = 0; index < percentages.size(); ++index) {
            if (mode == name(player_opacity_settings[index].mode)) return static_cast<float>(percentages[index]) / 100.f;
        }
        return 1.f;
    }
};

inline std::optional<int> parse_player_opacity(std::string_view text) noexcept {
    if (text.empty()) return std::nullopt;
    int percent{};
    const auto end = text.data() + text.size();
    const auto result = std::from_chars(text.data(), end, percent);
    if (result.ec != std::errc{} || result.ptr != end || percent < minimum_player_opacity || percent > maximum_player_opacity) {
        return std::nullopt;
    }
    return percent;
}

inline float nearby_player_opacity(float base, double horizontal, double vertical) noexcept {
    constexpr double near_distance = 100.;
    constexpr double far_distance = 300.;
    constexpr auto minimum = static_cast<float>(minimum_player_opacity) / 100.f;
    if (base == minimum) return base;
    const auto distance_squared = horizontal * horizontal + vertical * vertical;
    if (!(distance_squared < far_distance * far_distance)) return base;
    const auto nearby = std::max(base * .5f, minimum);
    if (distance_squared <= near_distance * near_distance) return nearby;
    const auto progress = (std::sqrt(distance_squared) - near_distance) / (far_distance - near_distance);
    const auto blend = static_cast<float>(progress * progress * (3. - 2. * progress));
    return std::lerp(nearby, base, blend);
}

}