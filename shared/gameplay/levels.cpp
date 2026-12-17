#include "levels.hpp"

#include <algorithm>
#include <random>
#include <ranges>
#include <cstdlib>
#include <stdexcept>

namespace multiplayer {

namespace {

constexpr std::array<LevelDescriptor, level_count> catalog{{
    {0, "DOWNTOWN_STORY_01", Chapter::downtown, TrackKind::story, 1},
    {1, "DOWNTOWN_STORY_02", Chapter::downtown, TrackKind::story, 2},
    {2, "DOWNTOWN_STORY_03", Chapter::downtown, TrackKind::story, 3},
    {3, "DOWNTOWN_STORY_04", Chapter::downtown, TrackKind::story, 4},
    {4, "DOWNTOWN_STORY_05", Chapter::downtown, TrackKind::story, 5},
    {5, "DOWNTOWN_STORY_06", Chapter::downtown, TrackKind::story, 6},
    {6, "DOWNTOWN_STORY_07", Chapter::downtown, TrackKind::story, 7},
    {7, "DOWNTOWN_STORY_08", Chapter::downtown, TrackKind::story, 8},
    {8, "DOWNTOWN_STORY_09", Chapter::downtown, TrackKind::story, 9},
    {9, "DOWNTOWN_STORY_10", Chapter::downtown, TrackKind::story, 10},
    {10, "DOWNTOWN_STORY_11", Chapter::downtown, TrackKind::story, 11},
    {11, "DOWNTOWN_BONUS_01", Chapter::downtown, TrackKind::bonus, 1},
    {12, "DOWNTOWN_BONUS_02", Chapter::downtown, TrackKind::bonus, 2},
    {13, "DOWNTOWN_BONUS_03", Chapter::downtown, TrackKind::bonus, 3},
    {14, "DOWNTOWN_BONUS_04", Chapter::downtown, TrackKind::bonus, 4},
    {15, "DOWNTOWN_BONUS_05", Chapter::downtown, TrackKind::bonus, 5},
    {16, "DOWNTOWN_BONUS_06", Chapter::downtown, TrackKind::bonus, 6},
    {17, "DOWNTOWN_BONUS_07", Chapter::downtown, TrackKind::bonus, 7},
    {18, "DOWNTOWN_BONUS_08", Chapter::downtown, TrackKind::bonus, 8},
    {19, "DOWNTOWN_BONUS_09", Chapter::downtown, TrackKind::bonus, 9},
    {20, "CONSTRUCTION_STORY_01", Chapter::construction, TrackKind::story, 1},
    {21, "CONSTRUCTION_STORY_02", Chapter::construction, TrackKind::story, 2},
    {22, "CONSTRUCTION_STORY_03", Chapter::construction, TrackKind::story, 3},
    {23, "CONSTRUCTION_STORY_04", Chapter::construction, TrackKind::story, 4},
    {24, "CONSTRUCTION_STORY_05", Chapter::construction, TrackKind::story, 5},
    {25, "CONSTRUCTION_STORY_06", Chapter::construction, TrackKind::story, 6},
    {26, "CONSTRUCTION_STORY_07", Chapter::construction, TrackKind::story, 7},
    {27, "CONSTRUCTION_STORY_08", Chapter::construction, TrackKind::story, 8},
    {28, "CONSTRUCTION_STORY_09", Chapter::construction, TrackKind::story, 9},
    {29, "CONSTRUCTION_STORY_10", Chapter::construction, TrackKind::story, 10},
    {30, "CONSTRUCTION_STORY_11", Chapter::construction, TrackKind::story, 11},
    {31, "CONSTRUCTION_BONUS_01", Chapter::construction, TrackKind::bonus, 1},
    {32, "CONSTRUCTION_BONUS_02", Chapter::construction, TrackKind::bonus, 2},
    {33, "CONSTRUCTION_BONUS_03", Chapter::construction, TrackKind::bonus, 3},
    {34, "CONSTRUCTION_BONUS_04", Chapter::construction, TrackKind::bonus, 4},
    {35, "CONSTRUCTION_BONUS_05", Chapter::construction, TrackKind::bonus, 5},
    {36, "CONSTRUCTION_BONUS_06", Chapter::construction, TrackKind::bonus, 6},
    {37, "CONSTRUCTION_BONUS_07", Chapter::construction, TrackKind::bonus, 7},
    {38, "CONSTRUCTION_BONUS_08", Chapter::construction, TrackKind::bonus, 8},
    {39, "CONSTRUCTION_BONUS_09", Chapter::construction, TrackKind::bonus, 9},
    {40, "TECHPARK_STORY_01", Chapter::technology_park, TrackKind::story, 1},
    {41, "TECHPARK_STORY_02", Chapter::technology_park, TrackKind::story, 2},
    {42, "TECHPARK_STORY_03", Chapter::technology_park, TrackKind::story, 3},
    {43, "TECHPARK_STORY_04", Chapter::technology_park, TrackKind::story, 4},
    {44, "TECHPARK_STORY_05", Chapter::technology_park, TrackKind::story, 5},
    {45, "TECHPARK_STORY_06", Chapter::technology_park, TrackKind::story, 6},
    {46, "TECHPARK_STORY_07", Chapter::technology_park, TrackKind::story, 7},
    {47, "TECHPARK_STORY_08", Chapter::technology_park, TrackKind::story, 8},
    {48, "TECHPARK_STORY_09", Chapter::technology_park, TrackKind::story, 9},
    {49, "TECHPARK_STORY_10", Chapter::technology_park, TrackKind::story, 10},
    {50, "TECHPARK_STORY_11", Chapter::technology_park, TrackKind::story, 11},
    {51, "TECHPARK_BONUS_01", Chapter::technology_park, TrackKind::bonus, 1},
    {52, "TECHPARK_BONUS_02", Chapter::technology_park, TrackKind::bonus, 2},
    {53, "TECHPARK_BONUS_03", Chapter::technology_park, TrackKind::bonus, 3},
    {54, "TECHPARK_BONUS_04", Chapter::technology_park, TrackKind::bonus, 4},
    {55, "TECHPARK_BONUS_05", Chapter::technology_park, TrackKind::bonus, 5},
    {56, "TECHPARK_BONUS_06", Chapter::technology_park, TrackKind::bonus, 6},
    {57, "TECHPARK_BONUS_07", Chapter::technology_park, TrackKind::bonus, 7},
    {58, "TECHPARK_BONUS_08", Chapter::technology_park, TrackKind::bonus, 8},
    {59, "TECHPARK_BONUS_09", Chapter::technology_park, TrackKind::bonus, 9},
}};

constexpr auto levels_by_index = [] {
    std::array<const LevelDescriptor*, level_count> result{};
    for (const auto& level : catalog) {
        if (level.wire_index >= result.size() || result[level.wire_index]) return decltype(result){};
        result[level.wire_index] = &level;
    }
    return result;
}();
static_assert(std::ranges::all_of(levels_by_index, [](const auto* level) { return level != nullptr; }));

}

const LevelDescriptor* level_descriptor(std::size_t index) noexcept {
    return index < levels_by_index.size() ? levels_by_index[index] : nullptr;
}

const std::array<std::string, level_count>& levels() {
    static const auto names = [] {
        std::array<std::string, level_count> result;
        for (const auto& level : catalog) result[level.wire_index] = level.name;
        return result;
    }();
    return names;
}

std::optional<std::size_t> level_index(std::string_view key) {
    if (key.size() > 40) {
        return {};
    }
    std::string upper(key);
    std::ranges::transform(upper, upper.begin(), [](char c) {
        return c >= 'a' && c <= 'z' ? static_cast<char>(c - ('a' - 'A')) : c;
    });
    if (upper.ends_with(".XML|PLAYER")) {
        upper.resize(upper.size() - 11);
    }
    const auto found = std::ranges::find(catalog, upper, &LevelDescriptor::name);
    if (found == catalog.end()) {
        return {};
    }
    return found->wire_index;
}

std::string level_key(std::size_t index) {
    auto key = levels().at(index);
    std::ranges::transform(key, key.begin(), [](char c) {
        return c >= 'A' && c <= 'Z' ? static_cast<char>(c + ('a' - 'A')) : c;
    });
    return key + ".xml|player";
}

bool matchmaking_map(std::size_t level) noexcept {
    const auto* map = level_descriptor(level);
    return map && map->chapter != Chapter::technology_park && debug_map_allowed(level);
}

bool debug_map_allowed(std::size_t level) noexcept {
    const auto* map = level_descriptor(level);
    if (!map) return false;
    const auto* setting = std::getenv("VECTOR_DEBUG_LEVELS");
    if (!setting || !*setting) return true;
    std::string_view pool(setting);
    while (!pool.empty()) {
        const auto end = pool.find(',');
        if (pool.substr(0, end) == map->name) return true;
        if (end == pool.npos) break;
        pool.remove_prefix(end + 1);
    }
    return false;
}

std::size_t default_lobby_level() {
    for (size_t index = 0; index < level_count; ++index) if (debug_map_allowed(index)) return index;
    throw std::runtime_error("The personal debug map pool has no supported maps");
}

std::vector<std::size_t> matchmaking_playlist(std::size_t first) {
    if (!matchmaking_map(first)) return {};
    std::vector<std::size_t> result{first};
    for (const auto& level : catalog) {
        if (level.wire_index != first && matchmaking_map(level.wire_index)) result.push_back(level.wire_index);
    }
    std::mt19937 random(std::random_device{}());
    std::shuffle(result.begin() + 1, result.end(), random);
    return result;
}

std::vector<std::size_t> infection_playlist(std::size_t first, bool matchmaking) {
    if (matchmaking ? !matchmaking_map(first) : !debug_map_allowed(first)) return {};
    const auto chase_track = [matchmaking](const LevelDescriptor& level) {
        if (matchmaking) return matchmaking_map(level.wire_index);
        return debug_map_allowed(level.wire_index) && level.kind == TrackKind::story;
    };
    std::vector<std::size_t> result{first};
    const auto position = std::ranges::find(catalog, first, &LevelDescriptor::wire_index);
    for (const auto& level : std::ranges::subrange(std::next(position), catalog.end())) {
        if (chase_track(level)) result.push_back(level.wire_index);
    }
    for (const auto& level : std::ranges::subrange(catalog.begin(), position)) {
        if (chase_track(level)) result.push_back(level.wire_index);
    }
    return result;
}

std::vector<std::size_t> ordered_route(std::size_t start, Route route) {
    const auto* first = level_descriptor(start);
    if (!first || !debug_map_allowed(start)) return {};
    if (route == Route::single) return {start};
    if (first->kind != TrackKind::story) return {};

    const auto route_position = [](const LevelDescriptor& level) { return std::pair{level.chapter, level.ordinal}; };
    std::vector<const LevelDescriptor*> stages;
    for (const auto& level : catalog) {
        if (debug_map_allowed(level.wire_index) && level.kind == TrackKind::story && route_position(level) >= route_position(*first)
            && (route != Route::location || level.chapter == first->chapter)) stages.push_back(&level);
    }
    std::ranges::sort(stages, {}, [&](const auto* level) { return route_position(*level); });
    std::vector<std::size_t> result;
    result.reserve(stages.size());
    for (const auto* stage : stages) result.push_back(stage->wire_index);
    return result;
}

}