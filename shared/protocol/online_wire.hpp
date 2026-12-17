#pragma once

#include "online_contract.hpp"
#include "protocol.hpp"

#include <filesystem>

namespace multiplayer {

static_assert(online_protocol == protocol_version);

inline constexpr std::string_view online_alpn = "vector-online-v3";
inline constexpr size_t max_ticket_length = 640;

std::string random_online_id();
bool valid_online_id(std::string_view value, size_t limit = 64) noexcept;
std::string online_sha256(std::string_view bytes);
void verify_online_resource(const std::filesystem::path& path, std::string_view expected);

Json open_admission_hello(std::string_view player, unsigned appearance);

}