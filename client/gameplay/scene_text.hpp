#pragma once

#include "protocol/protocol.hpp"

#include <algorithm>

namespace multiplayer::scene_detail {

inline std::string_view text(const Json& value) noexcept {
    return value.is_string() ? std::string_view(value.get_ref<const std::string&>()) : std::string_view{};
}

inline std::string_view bounded_text(const char* data, std::size_t size) noexcept {
    return {data, std::find(data, data + size, '\0')};
}

}