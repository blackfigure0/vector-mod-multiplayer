#pragma once

#include "gameplay/levels.hpp"
#include <algorithm>

namespace multiplayer {

inline constexpr std::array<std::string_view, 3> route_ids{"single", "location", "game"};

constexpr std::string_view route_id(Route route) {
    return route_ids.at(static_cast<std::size_t>(route));
}

constexpr std::optional<Route> route_from_id(std::string_view id) noexcept {
    const auto found = std::ranges::find(route_ids, id);
    if (found == route_ids.end()) return {};
    return static_cast<Route>(found - route_ids.begin());
}

namespace legacy_route {

inline constexpr std::array<std::string_view, 3> labels{"Одна карта", "Локация", "Вся игра"};

constexpr Route from_label(std::string_view label) noexcept {
    const auto found = std::ranges::find(labels, label);
    return found == labels.end() ? Route::single : static_cast<Route>(found - labels.begin());
}

}

}