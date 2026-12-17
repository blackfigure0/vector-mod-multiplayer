#pragma once

#include "panel.hpp"
#include "gameplay/lobbies.hpp"

namespace multiplayer::panel_detail {

constexpr std::size_t page_size = 4;
constexpr std::size_t directory_rows = 2;
constexpr double server_directory_refresh_seconds = 5.;

inline LobbyIdentity lobby_identity(const Json& lobby) {
    return {lobby.value("id", 0u), lobby.value("node", std::string{}), lobby.value("instance", std::string{})};
}

inline const ModeDescriptor& lobby_mode_descriptor(const Json& lobby) {
    return *mode_descriptor(online_match_mode(lobby.value("mode", "")).value_or(Mode::one_life));
}

inline bool has_lobby_space(const Json& lobby) {
    return !lobby.value("invite_only", true) && lobby.value("players", 0u) < lobby.value("capacity", 0u);
}

}