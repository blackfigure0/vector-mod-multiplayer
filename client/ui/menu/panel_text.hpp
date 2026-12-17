#pragma once

#include "gameplay/modes.hpp"

#include <vmod/localization.hpp>

#include <array>
#include <string>
#include <string_view>

namespace multiplayer {

inline std::string_view room_text_source(std::string_view text) noexcept {
    if (const auto mode = mode_from_name(text)) return mode_descriptor(*mode)->caption;
    return text;
}

inline std::string room_caption(const vmod::Translator& translator, std::string_view text) {
    return translator.text(room_text_source(text));
}

inline std::string waiting_caption(std::string text) {
    if (text.ends_with("...")) text.replace(text.size() - 3, 3, "…");
    return text;
}

struct LocalizedText {
    std::string_view key;
    std::string_view english;
};

inline std::string caption(const vmod::Translator& translator, LocalizedText text) {
    auto translated = translator.text(text.key);
    return translated == text.key ? translator.text(text.english) : translated;
}

inline constexpr LocalizedText multiplayer_entry{"menu.entry", "Multiplayer"};
inline constexpr LocalizedText multiplayer_title{"menu.title", "Multiplayer"};
inline constexpr LocalizedText network_debug_action{"menu.network_debug", "Network debug"};
inline constexpr LocalizedText network_debug_title{"debug.title", "Network debug"};
inline constexpr std::array route_captions{
    LocalizedText{"menu.route.single", "One map"},
    LocalizedText{"menu.route.location", "Location"},
    LocalizedText{"menu.route.story", "Story"},
};

}