#include "lobbies.hpp"
#include "protocol/route_wire.hpp"

#include <algorithm>
#include <random>

namespace multiplayer {
namespace {

constexpr double empty_lobby_seconds = 60.;
constexpr double create_cooldown_seconds = 10.;
constexpr std::string_view invite_alphabet = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";
constexpr std::size_t invite_length = 8;

void clear_ready(PlayerLobby& lobby) {
    for (auto& member : lobby.members) member.ready = false;
}

}

bool lobby_request(std::string_view type) noexcept {
    return type == "lobby_list" || type == "lobby_create" || type == "lobby_join"
        || type == "lobby_leave" || type == "lobby_close" || type == "lobby_edit" || type == "lobby_ready" || type == "lobby_start"
        || type == "lobby_rotate_code" || type == "lobby_join_code";
}

std::optional<std::string> normalize_lobby_code(std::string_view input) {
    const auto first = input.find_first_not_of(' ');
    if (first == input.npos) return {};
    input = input.substr(first, input.find_last_not_of(' ') - first + 1);
    if (input.size() != invite_length && (input.size() != invite_length + 1 || input[4] != '-')) return {};
    std::string code;
    for (std::size_t i = 0; i < input.size(); ++i) {
        if (i == 4 && input.size() == invite_length + 1) continue;
        const auto ch = input[i] >= 'a' && input[i] <= 'z' ? static_cast<char>(input[i] - 'a' + 'A') : input[i];
        if (invite_alphabet.find(ch) == invite_alphabet.npos) return {};
        code.push_back(ch);
    }
    return code;
}

std::optional<LobbySettings> read_lobby_settings(const Json& value, unsigned maximum_capacity,
                                                unsigned default_duration) {
    if (!value.is_object()) return {};
    const auto title = value.value("name", Json{});
    const auto level = value.value("level", Json{});
    const auto access = value.value("invite_only", Json{});
    const auto route = value.value("route", Json{});
    const auto mode = value.value("mode", Json{});
    const auto capacity = integer(value.value("capacity", Json{}), std::min(maximum_capacity, max_players));
    const auto duration = integer(value.value("duration_seconds", Json(default_duration)), lobby_durations.back());
    if (!title.is_string() || !level.is_string() || !access.is_boolean() || !route.is_string()
        || !mode.is_string() || !capacity || !duration || std::ranges::find(lobby_durations, *duration) == lobby_durations.end()) {
        return {};
    }
    const auto name_value = nickname(title.get_ref<const std::string&>());
    const auto level_value = level_index(level.get_ref<const std::string&>());
    const auto route_value = route_from_id(route.get_ref<const std::string&>());
    const auto mode_value = mode.is_string() ? online_match_mode(mode.get_ref<const std::string&>()) : std::nullopt;
    if (!name_value || !level_value || !debug_map_allowed(*level_value) || !route_value || !mode_value
        || !mode_descriptor(*mode_value)->supports_lobby() || *capacity < mode_descriptor(*mode_value)->minimum_players) return {};
    const auto preset = *route_value;
    if ((mode_descriptor(*mode_value)->single_map && preset != Route::single)
        || ordered_route(*level_value, preset).empty()) return {};
    return LobbySettings{*name_value, *mode_value, preset, *level_value, *capacity, access.get<bool>(), *duration};
}

Json PlayerLobby::snapshot(PlayerId viewer) const {
    Json value{{"id", id}, {"name", settings.name}, {"mode", name(settings.mode)},
               {"route", route_id(settings.route)}, {"level", levels()[settings.level]},
               {"capacity", settings.capacity}, {"invite_only", settings.invite_only},
               {"duration_seconds", settings.duration_seconds},
               {"players", members.size()}, {"playing", activity.has_value()}, {"settings_revision", settings_revision}};
    if (viewer) {
        value["activity"] = activity.value_or(0);
        value["owner"] = owner();
        if (viewer == owner()) value["invite_code"] = invite_code;
        auto roster = Json::array();
        for (const auto& member : members) {
            roster.push_back({{"player", member.player}, {"nickname", member.nickname}, {"ready", member.ready}});
        }
        value["members"] = std::move(roster);
    }
    return value;
}

const PlayerLobby* Lobbies::find(LobbyId id) const {
    const auto found = lobbies_.find(id);
    return found == lobbies_.end() ? nullptr : &found->second;
}

const PlayerLobby* Lobbies::for_player(PlayerId player) const {
    for (const auto& [id, lobby] : lobbies_) {
        if (std::ranges::find(lobby.members, player, &LobbyMember::player) != lobby.members.end()) return &lobby;
    }
    return nullptr;
}

LobbyResult Lobbies::create(LobbyMember owner, LobbySettings settings, double now) {
    if (for_player(owner.player)) return {0, "already_in_lobby"};
    const auto cooldown = create_after_.find(owner.player);
    if (cooldown != create_after_.end() && now < cooldown->second) return {0, "lobby_create_cooldown"};
    if (lobbies_.size() >= capacity_ || next_id_ == UINT32_MAX) return {0, "lobby_limit"};
    auto invite = new_invite_code();
    if (!invite) return {0, "lobby_code_unavailable"};
    const auto id = next_id_++;
    create_after_[owner.player] = now + create_cooldown_seconds;
    lobbies_.emplace(id, PlayerLobby{id, std::move(settings), {std::move(owner)}, std::move(*invite), 1, {}, {}});
    return {id, {}};
}

LobbyResult Lobbies::join(LobbyId id, PlayerId player, const PlayerState& state, std::string_view code) {
    if (const auto* current = for_player(player)) {
        if (current->id != id) return {0, "already_in_lobby"};
        if (!code.empty() && code != current->invite_code) return {0, "lobby_unavailable"};
        return {id, {}};
    }
    const auto found = lobbies_.find(id);
    if (found == lobbies_.end() || found->second.members.empty()) {
        return {0, "lobby_unavailable"};
    }
    auto& lobby = found->second;
    if ((lobby.settings.invite_only || !code.empty()) && code != lobby.invite_code) return {0, "lobby_unavailable"};
    if (lobby.members.size() >= lobby.settings.capacity) return {0, "lobby_full"};
    if (!supports_mode(state, lobby.settings.mode)) return {0, "mode_requires_support"};
    lobby.members.push_back({player, state.name});
    return {id, {}};
}

LobbyResult Lobbies::join_code(PlayerId player, const PlayerState& state, std::string_view code) {
    const auto found = std::ranges::find_if(lobbies_, [&](const auto& entry) {
        return !entry.second.members.empty() && entry.second.invite_code == code;
    });
    if (found == lobbies_.end()) return {0, "lobby_unavailable"};
    return join(found->first, player, state, code);
}

LobbyId Lobbies::leave(PlayerId player, double now) {
    const auto* current = for_player(player);
    if (!current) return 0;
    auto& lobby = lobbies_.at(current->id);
    std::erase_if(lobby.members, [player](const LobbyMember& member) { return member.player == player; });
    if (lobby.members.empty()) lobby.empty_since = now;
    return lobby.id;
}

std::string_view Lobbies::close(LobbyId id, PlayerId player) {
    const auto* lobby = find(id);
    if (!lobby || lobby->owner() != player) return "lobby_owner_required";
    if (lobby->activity) return "lobby_playing";
    lobbies_.erase(id);
    return {};
}

std::string_view Lobbies::edit(LobbyId id, PlayerId player, std::uint32_t revision, LobbySettings settings,
                               bool roster_supports_mode) {
    auto& lobby = lobbies_.at(id);
    if (lobby.owner() != player) return "lobby_owner_required";
    if (lobby.activity) return "lobby_playing";
    if (lobby.settings_revision != revision) return "lobby_settings_changed";
    if (settings.capacity < lobby.members.size()) return "lobby_capacity_too_small";
    if (lobby.settings == settings) return {};
    if (!roster_supports_mode) return "lobby_members_need_mode_support";
    if (lobby.settings_revision == UINT32_MAX) return "lobby_settings_exhausted";
    lobby.settings = std::move(settings);
    ++lobby.settings_revision;
    clear_ready(lobby);
    return {};
}

std::string_view Lobbies::ready(LobbyId id, PlayerId player, std::uint32_t revision, bool ready) {
    auto& lobby = lobbies_.at(id);
    if (lobby.activity) return "lobby_playing";
    if (lobby.settings_revision != revision) return "lobby_settings_changed";
    const auto member = std::ranges::find(lobby.members, player, &LobbyMember::player);
    if (member == lobby.members.end()) return "lobby_membership_changed";
    member->ready = ready;
    return {};
}

std::string_view Lobbies::rotate_code(LobbyId id, PlayerId player) {
    auto& lobby = lobbies_.at(id);
    if (lobby.owner() != player) return "lobby_owner_required";
    auto code = new_invite_code();
    if (!code) return "lobby_code_unavailable";
    lobby.invite_code = std::move(*code);
    return {};
}

std::optional<std::string> Lobbies::new_invite_code() const {
    try {
        std::random_device random;
        std::uniform_int_distribution<std::size_t> character(0, invite_alphabet.size() - 1);
        for (unsigned attempt = 0; attempt < 32; ++attempt) {
            std::string code(invite_length, ' ');
            for (auto& ch : code) ch = invite_alphabet[character(random)];
            if (std::ranges::none_of(lobbies_, [&](const auto& entry) { return entry.second.invite_code == code; })) return code;
        }
    } catch (const std::runtime_error&) {
        return {};
    }
    return {};
}

std::string_view Lobbies::can_start(const PlayerLobby& lobby, PlayerId player, std::uint32_t revision) const {
    if (lobby.owner() != player) return "lobby_owner_required";
    if (lobby.activity) return "lobby_playing";
    if (lobby.settings_revision != revision) return "lobby_settings_changed";
    if (lobby.members.size() < mode_descriptor(lobby.settings.mode)->minimum_players) return "lobby_needs_players";
    if (static_cast<std::size_t>(std::ranges::count(lobby.members, true, &LobbyMember::ready))
        < mode_descriptor(lobby.settings.mode)->minimum_players) return "lobby_not_ready";
    return {};
}

void Lobbies::started(LobbyId id, std::uint32_t activity) {
    auto& lobby = lobbies_.at(id);
    lobby.activity = activity;
    clear_ready(lobby);
}

std::vector<LobbyId> Lobbies::tick(double now, std::span<const std::uint32_t> active_activities) {
    std::erase_if(create_after_, [now](const auto& entry) { return now >= entry.second; });
    std::vector<LobbyId> updated;
    for (auto& [id, lobby] : lobbies_) {
        if (lobby.activity && std::ranges::find(active_activities, *lobby.activity) == active_activities.end()) {
            lobby.activity.reset();
            if (!lobby.members.empty()) updated.push_back(id);
        }
    }
    std::erase_if(lobbies_, [now](const auto& entry) {
        const auto& lobby = entry.second;
        return lobby.empty_since && now - *lobby.empty_since >= empty_lobby_seconds;
    });
    return updated;
}

Json Lobbies::listed() const {
    auto result = Json::array();
    for (const auto& [id, lobby] : lobbies_) {
        if (!lobby.settings.invite_only && !lobby.members.empty()) result.push_back(lobby.snapshot());
    }
    return result;
}

std::vector<LobbyInvitation> Lobbies::invitations() const {
    std::vector<LobbyInvitation> result;
    for (const auto& [id, lobby] : lobbies_) {
        if (!lobby.members.empty()) result.push_back({id, lobby.invite_code});
    }
    return result;
}

}