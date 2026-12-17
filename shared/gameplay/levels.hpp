#pragma once

#include <array>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace multiplayer {

inline constexpr std::size_t level_count = 60;
enum class Chapter { downtown = 1, construction = 2, technology_park = 3 };
enum class TrackKind { story, bonus };

struct LevelDescriptor {
    std::size_t wire_index;
    std::string_view name;
    Chapter chapter;
    TrackKind kind;
    unsigned ordinal;
};

const LevelDescriptor* level_descriptor(std::size_t index) noexcept;

enum class Route { single, location, game };

const std::array<std::string, level_count>& levels();
std::optional<std::size_t> level_index(std::string_view key);
std::string level_key(std::size_t index);
bool matchmaking_map(std::size_t level) noexcept;
bool debug_map_allowed(std::size_t level) noexcept;
std::size_t default_lobby_level();
std::vector<std::size_t> matchmaking_playlist(std::size_t first);
std::vector<std::size_t> infection_playlist(std::size_t first, bool matchmaking = false);
std::vector<std::size_t> ordered_route(std::size_t start, Route route);

}