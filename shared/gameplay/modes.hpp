#pragma once

#include <array>
#include <optional>
#include <string_view>

namespace multiplayer {

enum class Mode { free_roam, one_life, team, hunter, infection, versus };
enum class ModeArtwork { classic, hunter };

struct ModeDescriptor {
    Mode mode;
    std::string_view wire_name;
    std::string_view caption;
    std::string_view round_title;
    unsigned minimum_players;
    unsigned minimum_round_players;
    bool contact;
    unsigned minimum_series_players;
    unsigned maximum_series_players;
    ModeArtwork artwork;
    unsigned queue_order;
    bool single_map;
    bool hunter_geometry;
    bool client_support;
    bool simulation_support;

    constexpr bool supports_lobby() const noexcept {
        return minimum_round_players > 0 && mode != Mode::versus;
    }

    constexpr bool supports_queue() const noexcept {
        return maximum_series_players > 0;
    }
};

inline constexpr std::array mode_descriptors{
#include "mode_descriptors.inc"
};

constexpr const ModeDescriptor* mode_descriptor(Mode mode) noexcept {
    for (const auto& descriptor : mode_descriptors) {
        if (descriptor.mode == mode) return &descriptor;
    }
    return nullptr;
}

constexpr std::optional<Mode> mode_from_name(std::string_view wire_name) noexcept {
    for (const auto& descriptor : mode_descriptors) {
        if (descriptor.wire_name == wire_name) return descriptor.mode;
    }
    return {};
}

constexpr std::optional<Mode> online_match_mode(std::string_view wire_name) noexcept {
    const auto mode = mode_from_name(wire_name);
    if (!mode || !mode_descriptor(*mode)->minimum_round_players) return {};
    return mode;
}

constexpr std::string_view name(Mode mode) noexcept {
    const auto* descriptor = mode_descriptor(mode);
    return descriptor ? descriptor->wire_name : std::string_view{};
}

constexpr bool queue_roster_size(Mode mode, std::size_t players) noexcept {
    const auto* descriptor = mode_descriptor(mode);
    return descriptor && descriptor->supports_queue()
        && players >= descriptor->minimum_series_players && players <= descriptor->maximum_series_players;
}

constexpr bool client_supports_mode(const ModeDescriptor& mode, bool infection_available) noexcept {
    return !mode.client_support || (mode.mode == Mode::infection && infection_available);
}

constexpr bool uses_contact(Mode mode) noexcept {
    const auto* descriptor = mode_descriptor(mode);
    return descriptor && descriptor->contact;
}

}