#pragma once

#include "protocol.hpp"

namespace multiplayer {

inline constexpr std::size_t activity_header_size = 12;

struct ActivityPacket {
    std::uint64_t generation{};
    std::string_view payload;
};

std::optional<std::string> activity_datagram(std::uint64_t, std::string_view);
std::optional<ActivityPacket> read_activity_datagram(std::string_view);
std::optional<std::string> activity_stream(std::uint64_t, std::string_view);
std::optional<ActivityPacket> read_activity_stream(std::string_view);
std::optional<std::string> activity_control(std::uint64_t, const Json&);
std::optional<std::uint64_t> activity_generation(const Json&);
std::optional<std::string> activity_request(std::uint64_t, std::string_view);

}