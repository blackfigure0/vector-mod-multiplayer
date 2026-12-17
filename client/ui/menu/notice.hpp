#pragma once

#include "panel_text.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <optional>
#include <string>

namespace multiplayer {

enum class Notice {
    none,
    connected,
    credential_error,
    discord_expired,
    device_store_full,
    discord_unavailable,
    browser_failed,
    worker_stopping,
    connecting,
    loading_lobbies,
    finding_server,
    loading_servers,
    select_server,
    connecting_server,
    free_roam_failed,
    location_menu_failed,
    copy_succeeded,
    copy_failed,
    joining_lobby,
    lobby_send_failed,
    invalid_invitation,
    update_failed,
    loading_player_failed,
    not_enough_hunters,
    loading_players_timeout,
    match_cancelled,
    submission_failed,
    disconnected,
    leaving,
    reconnecting,
    changing_servers,
    leave_failed,
    room_data_failed,
    departure_timeout,
    tutorial_policy_failed,
    hunter_presentation_failed,
    request_pending,
    queue_requires_connection,
    lobby_code_rejected,
    trying_next_server,
    participation_ended,
    online_connection_failed,
    online_identity_connected,
    moderated,
    online_incompatible,
    online_rate_limited,
    online_unavailable,
    online_room_closed,
    online_room_full,
    online_admission_rejected,
    lobby_unavailable,
    lobby_full,
    lobby_playing,
    lobby_membership_changed,
    lobby_owner_required,
    lobby_settings_changed,
    lobby_not_ready,
    lobby_needs_players,
    mode_requires_support,
    lobby_members_need_mode_support,
    already_in_lobby,
    lobby_create_cooldown,
    lobby_limit,
    lobby_capacity_too_small,
    lobby_match_unavailable,
    invalid_lobby_settings,
    post_match_expired,
    lobby_failed,
    queue_requires_free_session,
    already_assigned,
    stale_assignment,
    assignment_committed,
    queue_full,
    queue_failed,
    online_banned,
    match_departure_warning,
    matchmaking_restricted,
    matchmaking_policy_unavailable,
    count
};

inline constexpr std::array notice_texts{
    LocalizedText{"notice.none", ""},
    LocalizedText{"notice.connected", "Connected"},
    LocalizedText{"notice.credential_error", "Could not access saved sign-in. Check Windows Credential Manager."},
    LocalizedText{"notice.discord_expired", "Discord sign-in expired or was cancelled. Try again."},
    LocalizedText{"notice.device_store_full", "Saved device limit reached. Contact the server operator."},
    LocalizedText{"notice.discord_unavailable", "Discord sign-in is unavailable on this server."},
    LocalizedText{"notice.browser_failed", "Could not open your browser. Try again."},
    LocalizedText{"notice.worker_stopping", "The previous multiplayer worker is still stopping. Try again."},
    LocalizedText{"notice.connecting", "Connecting..."},
    LocalizedText{"notice.loading_lobbies", "Loading player lobbies..."},
    LocalizedText{"notice.finding_server", "Finding a server..."},
    LocalizedText{},
    LocalizedText{"notice.select_server", "Select an online server."},
    LocalizedText{"notice.connecting_server", "Connecting to the selected server..."},
    LocalizedText{"notice.free_roam_failed", "Could not enter free roam."},
    LocalizedText{"notice.location_menu_failed", "Could not open location selection. Return to the main menu and try Free roam again."},
    LocalizedText{"notice.copy_succeeded", "Lobby code copied."},
    LocalizedText{"notice.copy_failed", "Could not copy the lobby code."},
    LocalizedText{"notice.joining_lobby", "Joining lobby..."},
    LocalizedText{"notice.lobby_send_failed", "Could not send the lobby request."},
    LocalizedText{"notice.invalid_invitation", "Enter a valid invitation code."},
    LocalizedText{"notice.update_failed", "Multiplayer could not complete the request."},
    LocalizedText{"notice.loading_player_failed", "A participant failed to load the level."},
    LocalizedText{"notice.not_enough_hunters", "Not enough players to start a hunt."},
    LocalizedText{"notice.loading_players_timeout", "Participants did not confirm level loading and game control."},
    LocalizedText{"notice.match_cancelled", "Match cancelled."},
    LocalizedText{"notice.submission_failed", "Could not submit the request. Try again."},
    LocalizedText{"notice.disconnected", "Disconnected"},
    LocalizedText{"notice.leaving", "Leaving room..."},
    LocalizedText{"notice.reconnecting", "Connection lost. Reconnecting..."},
    LocalizedText{"notice.changing_servers", "Changing servers..."},
    LocalizedText{"notice.leave_failed", "Could not send the leave request. Disconnected locally."},
    LocalizedText{"notice.room_data_failed", "Could not send required room data. Disconnected from the room."},
    LocalizedText{"notice.departure_timeout", "The room did not respond. Disconnected locally."},
    LocalizedText{"notice.tutorial_policy_failed", "Could not apply competitive tutorial policy. Disconnected from the room."},
    LocalizedText{"notice.hunter_presentation_failed", "Native Hunter presentation is unavailable."},
    LocalizedText{"notice.request_pending", "A server request is still in progress."},
    LocalizedText{"notice.queue_requires_connection", "Connect to a server before searching or accepting."},
    LocalizedText{"notice.lobby_code_rejected", "Lobby code is invalid or expired."},
    LocalizedText{"notice.trying_next_server", "Trying another server..."},
    LocalizedText{"notice.participation_ended", "In room. Match participation ended."},
    LocalizedText{"notice.online_connection_failed", "Could not authenticate or enter the online room."},
    LocalizedText{"notice.online_identity_connected", "This player is already connected."},
    LocalizedText{"notice.moderated", "Online connection removed by a moderator."},
    LocalizedText{"notice.online_incompatible", "Version mismatch. Check for an update in the main menu."},
    LocalizedText{"notice.online_rate_limited", "Too many requests. Try again shortly."},
    LocalizedText{"notice.online_unavailable", "The online server is unavailable. Try again shortly."},
    LocalizedText{"notice.online_room_closed", "The online room is not accepting players."},
    LocalizedText{"notice.online_room_full", "The online room is full."},
    LocalizedText{"notice.online_admission_rejected", "Online admission was rejected or expired."},
    LocalizedText{"notice.lobby_unavailable", "Lobby unavailable. Refresh the list."},
    LocalizedText{"notice.lobby_full", "This lobby is full."},
    LocalizedText{"notice.lobby_playing", "This lobby is playing a match."},
    LocalizedText{"notice.lobby_membership_changed", "You are no longer in this lobby."},
    LocalizedText{"notice.lobby_owner_required", "Only the owner can do that."},
    LocalizedText{"notice.lobby_settings_changed", "Lobby settings changed. Review them first."},
    LocalizedText{"notice.lobby_not_ready", "More ready players are needed to start."},
    LocalizedText{"notice.lobby_needs_players", "More players are needed to start."},
    LocalizedText{"notice.mode_requires_support", "This game mode is unavailable on this client."},
    LocalizedText{"notice.lobby_members_need_mode_support", "Some lobby members cannot play this mode."},
    LocalizedText{"notice.already_in_lobby", "Leave your current lobby before joining another."},
    LocalizedText{"notice.lobby_create_cooldown", "Wait a few seconds before creating another lobby."},
    LocalizedText{"notice.lobby_limit", "This server has reached its lobby limit."},
    LocalizedText{"notice.lobby_capacity_too_small", "Capacity is below the current player count."},
    LocalizedText{"notice.lobby_match_unavailable", "This group cannot start a match right now."},
    LocalizedText{"notice.invalid_lobby_settings", "Check the lobby name, mode, route and capacity."},
    LocalizedText{"notice.post_match_expired", "These match options have expired."},
    LocalizedText{"notice.lobby_failed", "Could not complete the lobby request."},
    LocalizedText{"notice.queue_requires_free_session", "Leave your lobby or match before searching."},
    LocalizedText{"notice.already_assigned", "You already have a match assignment."},
    LocalizedText{"notice.stale_assignment", "This match offer is no longer available."},
    LocalizedText{"notice.assignment_committed", "The match is already starting."},
    LocalizedText{"notice.queue_full", "Matchmaking is busy. Try again shortly."},
    LocalizedText{"notice.queue_failed", "Could not update matchmaking."},
    LocalizedText{"notice.online_banned", "You are banned from this online server."},
    LocalizedText{"notice.match_departure_warning", "You left an active matchmaking match. Repeated departures may restrict matchmaking."},
    LocalizedText{"notice.matchmaking_restricted", "Access to matchmaking is restricted for your account."},
    LocalizedText{"notice.matchmaking_policy_unavailable", "Matchmaking is temporarily unavailable."},
};
static_assert(notice_texts.size() == static_cast<std::size_t>(Notice::count));

inline constexpr LocalizedText notice_text(Notice notice) {
    return notice_texts[static_cast<std::size_t>(notice)];
}

struct NoticeReason {
    std::string_view code;
    Notice notice;
};

struct ServerNotice {
    Notice kind;
    std::string id;
    std::optional<double> restriction_ends_at;

    std::optional<std::uint64_t> seconds_left(double now) const noexcept {
        if (!restriction_ends_at) return {};
        return static_cast<std::uint64_t>(std::ceil(std::max(0., *restriction_ends_at - now)));
    }
};

inline ServerNotice matchmaking_restriction_notice(std::optional<double> expires, std::optional<double> server_now,
                                                    double received_at) {
    constexpr double latest_server_timestamp = 253402300799.;
    const auto valid = [&](double stamp) { return stamp > 0. && stamp <= latest_server_timestamp; };
    std::optional<double> deadline;
    if (expires && server_now && valid(*expires) && valid(*server_now))
        deadline = received_at + std::max(0., *expires - *server_now);
    return {Notice::matchmaking_restricted, {}, deadline};
}

inline std::string server_notice_caption(const vmod::Translator& translator, Notice kind,
                                         std::optional<std::uint64_t> seconds_left) {
    if (!seconds_left) return caption(translator, notice_text(kind));
    if (!*seconds_left)
        return caption(translator, {"notice.matchmaking_restriction_elapsed",
            "Your matchmaking wait has ended. Try searching again."});
    const auto padded = [](std::uint64_t value) { return value < 10 ? "0" + std::to_string(value) : std::to_string(value); };
    const auto minutes = *seconds_left / 60;
    const auto hours = minutes / 60;
    auto time = hours ? std::to_string(hours) + ":" + padded(minutes % 60) : std::to_string(minutes);
    time += ":" + padded(*seconds_left % 60);
    return translator.format("You can't use matchmaking for another {time}.", {{"time", time}});
}

template<std::size_t Size>
Notice reason_notice(std::string_view code, const std::array<NoticeReason, Size>& reasons, Notice fallback) {
    const auto found = std::ranges::find(reasons, code, &NoticeReason::code);
    return found != reasons.end() ? found->notice : fallback;
}

inline Notice legacy_notice(std::string_view status, Notice fallback = Notice::update_failed) {
    static constexpr std::array reports{
        NoticeReason{"Disconnected", Notice::disconnected},
        NoticeReason{"Changing servers...", Notice::changing_servers},
        NoticeReason{"Connection lost. Reconnecting...", Notice::reconnecting},
        NoticeReason{"A server request is still in progress.", Notice::request_pending},
        NoticeReason{"Connect to a server before searching or accepting.", Notice::queue_requires_connection},
        NoticeReason{"Could not send the lobby request.", Notice::lobby_send_failed},
        NoticeReason{"Lobby unavailable. Refresh the list.", Notice::lobby_unavailable},
        NoticeReason{"Lobby code is invalid or expired.", Notice::lobby_code_rejected},
        NoticeReason{"Trying another server...", Notice::trying_next_server},
        NoticeReason{"In room. Match participation ended.", Notice::participation_ended},
        NoticeReason{"Could not authenticate or enter the online room.", Notice::online_connection_failed},
        NoticeReason{"A participant failed to load the level.", Notice::loading_player_failed},
        NoticeReason{"Not enough players to start a hunt.", Notice::not_enough_hunters},
        NoticeReason{"Participants did not confirm level loading and game control.", Notice::loading_players_timeout},
    };
    if (status.empty()) return Notice::none;
    if (status.starts_with("Online connection removed by moderator.")) return Notice::moderated;
    if (status.starts_with("Online access banned.")) return Notice::online_banned;
    return reason_notice(status, reports, fallback);
}

inline Notice online_notice(std::string_view code, std::string_view diagnostic,
                            Notice legacy_fallback = Notice::disconnected) {
    static constexpr std::array reasons{
        NoticeReason{"room_full", Notice::online_room_full},
        NoticeReason{"room_closed", Notice::online_room_closed},
        NoticeReason{"identity_connected", Notice::online_identity_connected},
        NoticeReason{"moderation", Notice::moderated},
        NoticeReason{"online_banned", Notice::online_banned},
        NoticeReason{"incompatible", Notice::online_incompatible},
        NoticeReason{"incompatible_version", Notice::online_incompatible},
        NoticeReason{"credential_error", Notice::credential_error},
        NoticeReason{"discord_expired", Notice::discord_expired},
        NoticeReason{"session_expired", Notice::discord_expired},
        NoticeReason{"device_store_full", Notice::device_store_full},
        NoticeReason{"discord_unavailable", Notice::discord_unavailable},
        NoticeReason{"invitation_rejected", Notice::invalid_invitation},
        NoticeReason{"admission_rejected", Notice::online_admission_rejected},
        NoticeReason{"rate_limited", Notice::online_rate_limited},
        NoticeReason{"service_unavailable", Notice::online_unavailable},
        NoticeReason{"node_unavailable", Notice::online_unavailable},
        NoticeReason{"node_not_found", Notice::online_unavailable},
        NoticeReason{"lobby_code_not_found", Notice::lobby_code_rejected},
    };
    if (code.empty()) return legacy_notice(diagnostic, legacy_fallback);
    return reason_notice(code, reasons, Notice::online_connection_failed);
}

inline Notice lobby_notice(std::string_view code) {
    static constexpr std::array reasons{
        NoticeReason{"lobby_unavailable", Notice::lobby_unavailable},
        NoticeReason{"lobby_full", Notice::lobby_full},
        NoticeReason{"lobby_playing", Notice::lobby_playing},
        NoticeReason{"lobby_membership_changed", Notice::lobby_membership_changed},
        NoticeReason{"lobby_owner_required", Notice::lobby_owner_required},
        NoticeReason{"lobby_settings_changed", Notice::lobby_settings_changed},
        NoticeReason{"lobby_not_ready", Notice::lobby_not_ready},
        NoticeReason{"lobby_needs_players", Notice::lobby_needs_players},
        NoticeReason{"mode_requires_support", Notice::mode_requires_support},
        NoticeReason{"lobby_members_need_mode_support", Notice::lobby_members_need_mode_support},
        NoticeReason{"already_in_lobby", Notice::already_in_lobby},
        NoticeReason{"lobby_create_cooldown", Notice::lobby_create_cooldown},
        NoticeReason{"lobby_limit", Notice::lobby_limit},
        NoticeReason{"lobby_capacity_too_small", Notice::lobby_capacity_too_small},
        NoticeReason{"lobby_match_unavailable", Notice::lobby_match_unavailable},
        NoticeReason{"invalid_lobby_settings", Notice::invalid_lobby_settings},
        NoticeReason{"post_match_expired", Notice::post_match_expired},
    };
    return reason_notice(code, reasons, Notice::lobby_failed);
}

inline Notice queue_notice(std::string_view code) {
    static constexpr std::array reasons{
        NoticeReason{"queue_requires_free_session", Notice::queue_requires_free_session},
        NoticeReason{"mode_requires_support", Notice::mode_requires_support},
        NoticeReason{"already_assigned", Notice::already_assigned},
        NoticeReason{"stale_assignment", Notice::stale_assignment},
        NoticeReason{"assignment_committed", Notice::assignment_committed},
        NoticeReason{"queue_full", Notice::queue_full},
        NoticeReason{"matchmaking_restricted", Notice::matchmaking_restricted},
        NoticeReason{"matchmaking_policy_unavailable", Notice::matchmaking_policy_unavailable},
    };
    return reason_notice(code, reasons, Notice::queue_failed);
}

}