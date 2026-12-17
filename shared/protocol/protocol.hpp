#pragma once

#include "gameplay/round.hpp"

#include <json.hpp>

#include <array>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace multiplayer {

using Json = nlohmann::ordered_json;
using Digest = std::array<std::uint8_t, 16>;
using Point = std::array<double, 2>;
inline constexpr unsigned protocol_version = 34;
inline constexpr unsigned max_control_size = 32768;
inline constexpr unsigned max_datagram_size = 1200;
inline constexpr unsigned max_vertices = 128;
inline constexpr unsigned max_players = 8;
inline constexpr unsigned server_capacity_limit = 50;
inline constexpr std::uint16_t local_server_port = 27897;
inline constexpr double interpolation_delay = .075;
inline constexpr double room_tick_interval = 1. / 30;
inline constexpr double state_send_interval = 1. / 30;
inline constexpr double network_poll_interval = .002;
inline constexpr std::string_view motion_catalog =
    "eed9e3f46bddf483c4c59ce352624ae78634a13294e51ca719d5d2a48ed6c7ab";

struct Pose {
    PlayerId player{};
    std::uint32_t epoch{};
    std::uint32_t sequence{};
    double stamp{};
    Digest level{};
    Digest mesh{};
    Point anchor{};
    std::vector<Point> vertices;
    std::vector<float> depths;
};

struct Motion {
    PlayerId player{};
    std::uint32_t epoch{};
    std::uint32_t sequence{};
    double stamp{};
    std::array<double, 3> root{};
    std::uint16_t animation{};
    std::uint16_t frame{};
    std::uint8_t step{};
    std::uint8_t divisions{};
    std::int8_t direction{};
    std::uint8_t nodes{};
    std::vector<std::pair<std::uint8_t, std::array<double, 3>>> corrections;
};

std::optional<Json> parse_json(std::string_view data, std::size_t max_size);
std::optional<Json> read_control(std::string_view data);
std::string control(const Json& message);
std::optional<std::uint32_t> integer(const Json& value, std::uint32_t maximum);
std::optional<double> number(const Json& value);
std::optional<std::string> nickname(std::string_view value);
bool valid_appearance(unsigned code) noexcept;
bool blocked_level(std::string_view level);
Digest digest(std::string_view data) noexcept;
std::optional<Json> normalize_mesh(const Json& mesh);
std::optional<Pose> decode_pose(std::string_view data);
std::optional<std::string> encode_pose(const Pose& pose);
std::optional<Motion> decode_motion(std::string_view data);
inline bool motion_packet(std::string_view data) noexcept {
    return data.starts_with("VMS1") || data.starts_with("VMS2");
}
std::optional<std::string> encode_motion(const Motion& motion, bool packed = false);

}