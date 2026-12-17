#pragma once

#include "levels.hpp"
#include "match_duration.hpp"
#include "replication/replication.hpp"

#include <map>

namespace multiplayer {

using LobbyId = std::uint32_t;

struct LobbySettings {
    std::string name;
    Mode mode;
    Route route;
    std::size_t level;
    unsigned capacity;
    bool invite_only;
    unsigned duration_seconds = default_lobby_duration;

    bool operator==(const LobbySettings&) const = default;
};

struct LobbyMember {
    PlayerId player;
    std::string nickname;
    bool ready{};
};

struct PlayerLobby {
    LobbyId id;
    LobbySettings settings;
    std::vector<LobbyMember> members;
    std::string invite_code;
    std::uint32_t settings_revision = 1;
    std::optional<std::uint32_t> activity;
    std::optional<double> empty_since;

    PlayerId owner() const noexcept { return members.empty() ? PlayerId{} : members.front().player; }
    Json snapshot(PlayerId viewer = 0) const;
};

struct LobbyInvitation {
    LobbyId id;
    std::string code;
};

struct LobbyResult {
    LobbyId lobby{};
    std::string_view error;
};

class Lobbies {
public:
    explicit Lobbies(unsigned capacity) : capacity_(capacity) {}

    const PlayerLobby* find(LobbyId id) const;
    const PlayerLobby* for_player(PlayerId player) const;
    LobbyResult create(LobbyMember, LobbySettings, double now);
    LobbyResult join(LobbyId, PlayerId, const PlayerState&, std::string_view code = {});
    LobbyResult join_code(PlayerId, const PlayerState&, std::string_view code);
    LobbyId leave(PlayerId, double now);
    std::string_view close(LobbyId, PlayerId);
    std::string_view edit(LobbyId, PlayerId, std::uint32_t revision, LobbySettings, bool roster_supports_mode);
    std::string_view ready(LobbyId, PlayerId, std::uint32_t revision, bool);
    std::string_view rotate_code(LobbyId, PlayerId);
    std::string_view can_start(const PlayerLobby&, PlayerId, std::uint32_t revision) const;
    void started(LobbyId, std::uint32_t activity);
    std::vector<LobbyId> tick(double now, std::span<const std::uint32_t> active_activities);
    Json listed() const;
    std::vector<LobbyInvitation> invitations() const;

private:
    std::optional<std::string> new_invite_code() const;
    unsigned capacity_;
    LobbyId next_id_ = 1;
    std::map<LobbyId, PlayerLobby> lobbies_;
    std::map<PlayerId, double> create_after_;
};

std::optional<LobbySettings> read_lobby_settings(const Json&, unsigned maximum_capacity,
                                                unsigned default_duration = default_lobby_duration);
std::optional<std::string> normalize_lobby_code(std::string_view);
bool lobby_request(std::string_view type) noexcept;

}