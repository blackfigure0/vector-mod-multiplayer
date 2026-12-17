#include "game_server.hpp"

#include <algorithm>
#include <cmath>
#include <set>

namespace multiplayer {

struct MatchGroup {
    std::uint32_t activity;
    Mode mode;
    Route route;
    std::size_t level;
    unsigned capacity;
    bool custom_lobby{};
    LobbyId lobby{};
    std::uint32_t lobby_revision = 1;
    std::optional<double> completed_at;
    Json results;
};

constexpr double post_match_seconds = 90.;

struct GameServer::Activity final : Transport {
    Activity(GameServer& server, std::uint32_t identity)
        : owner(server), id(identity), room(*this, max_players) {
#ifdef MULTIPLAYER_SIMULATION
        if (server.simulation_content_) room.set_simulation(server.simulation_content_);
#endif
    }

    bool send(Connection connection, std::string_view bytes, bool reliable) override {
        return owner.send_scoped(id, connection, bytes, reliable);
    }
    void close(Connection connection, const char* text, DisconnectCode code) override {
        owner.transport_.close(connection, text, code);
    }
    void close(Connection connection, const char* reason) override { owner.transport_.close(connection, reason); }

    GameServer& owner;
    std::uint32_t id;
    Room room;
    std::shared_ptr<MatchGroup> group;
};

GameServer::GameServer(Transport& transport, unsigned capacity, std::string instance)
    : transport_(transport), sessions_(capacity, 2), lobbies_(capacity),
      instance_(std::move(instance)), max_activities_(capacity + 1) {
    activities_.emplace(1, std::make_unique<Activity>(*this, 1));
}

GameServer::~GameServer() = default;

#ifdef MULTIPLAYER_SIMULATION
void GameServer::set_simulation(std::shared_ptr<const SimulationContent> content) {
    if (!content || sessions_.size()) throw std::logic_error("Configure simulation before admitting server sessions");
    simulation_content_ = std::move(content);
    for (auto& [id, activity] : activities_) activity->room.set_simulation(simulation_content_);
}
#endif

Room& GameServer::public_room() { return activities_.at(1)->room; }

Room* GameServer::room(std::uint32_t activity) {
    const auto found = activities_.find(activity);
    return found == activities_.end() ? nullptr : &found->second->room;
}

SessionAdmission GameServer::join(Connection connection, std::string identity, unsigned appearance, std::string verified_name) {
    const auto admitted = sessions_.admit(connection, std::move(identity), appearance);
    if (admitted != SessionAdmission::accepted) return admitted;
    auto* player = sessions_.find(connection);
    player->verified_name = std::move(verified_name);
    if (!send(connection, control({{"type", "welcome"}, {"nickname", player->verified_name}, {"player", player->player}, {"instance", instance_},
            {"identity", player->identity}, {"server_session", true}, {"activity_generation", player->generation}}), true)) {
        sessions_.disconnected(connection);
        return SessionAdmission::invalid;
    }
    return admitted;
}

bool GameServer::send_activity(Connection connection, const ServerSession& player) {
    return send(connection, control({{"type", "activity"}, {"scope", player.activity},
        {"activity_generation", player.generation}, {"kind", player.activity == 0 ? "menu"
            : player.activity == 1 ? "free_roam" : "match"}}), true);
}

bool GameServer::move(Connection connection, std::uint32_t activity, double now) {
    auto* player = sessions_.find(connection);
    if (!player || (activity && !activities_.contains(activity))) return false;
    if (player->activity == activity) return true;
    if (activity && room(activity)->player_count() >= max_players) return false;
    if (player->generation == UINT64_MAX) {
        transport_.close(connection, "Activity generation exhausted", DisconnectCode::protocol);
        return false;
    }
    if (auto* previous = room(player->activity)) {
        previous->disconnected(connection, now);
        if (player->activity > 1 && !previous->match_finished()) player->match_group.reset();
    }
    player->activity = activity;
    player->menu_population_revision = 0;
    player->entered_activity_level = false;
    ++player->generation;
    if (!send_activity(connection, *player)) {
        transport_.close(connection, "Unable to deliver activity transition", DisconnectCode::protocol);
        return false;
    }
    if (!activity) return true;
    auto* next = room(activity);
    if (!next->join(connection, player->player, player->appearance)) return false;
    if (player->state && !next->receive(connection, control({{"type", "state"}, {"state", write_state(*player->state)}}), now))
        return false;
    return true;
}

bool GameServer::enter_public(Connection connection, double now) { return move(connection, 1, now); }
bool GameServer::leave_activity(Connection connection, double now) {
    const auto* player = sessions_.find(connection);
    if (!player) return false;
    if (!player->activity) return send_activity(connection, *player);
    return move(connection, 0, now);
}

bool GameServer::advertise(Connection connection, ServerSession& player, const Json& message, double now) {
    const auto state = read_state(message.value("state", Json{}));
    if (!state || (player.state && !valid_transition(*player.state, *state))) return false;
    auto* active_room = room(player.activity);
    const bool private_match = player.activity > 1;
    if (private_match && !active_room) return false;
    const bool left_level = player.entered_activity_level || (player.state && !player.state->level.empty());
    const bool awaiting_first_level = private_match && active_room->match_active() && !left_level;
    const bool return_to_menu = state->menu && !awaiting_first_level;
    const bool changed_level = private_match && active_room->match_active() && !state->level.empty()
        && !active_room->round().level.empty() && state->level != active_room->round().level;
    if (!return_to_menu && !changed_level && active_room
        && !active_room->receive(connection, control(message), now)) return false;
    const bool first_state = !player.state.has_value();
    player.state = *state;
    player.appearance = state->appearance;
    if (!state->menu && !state->level.empty()) player.entered_activity_level = true;
    if (return_to_menu) {
        if (!move(connection, 0u, now)) return false;
    } else if (changed_level || (!state->menu && !player.activity)) {
        if (!enter_public(connection, now)) return false;
    }
    return !first_state || send_session_message(connection, {{"type", "session_ready"}});
}

bool GameServer::receive(Connection connection, std::string_view bytes, double now) {
    auto* player = sessions_.find(connection);
    if (!player || !std::isfinite(now) || now < 0) return false;
    if (!bytes.starts_with('J')) {
        const auto packet = read_activity_datagram(bytes);
        if (!packet) return false;
        if (packet->generation != player->generation) return true;
        auto* active_room = room(player->activity);
        return !active_room || active_room->receive(connection, packet->payload, now);
    }
    auto message = read_control(bytes);
    if (!message) return false;
    const auto generation = activity_generation(*message);
    if (!generation) return false;
    const auto type = message->value("type", Json{});
    if (*generation != player->generation) {
        const auto request = integer(message->value("lobby_request", Json{}), UINT32_MAX);
        if (request && *request && type.is_string() && lobby_request(type.get_ref<const std::string&>())) {
            return send_session_message(connection, {{"type", "lobby_error"}, {"operation", type},
                {"lobby_request", *request}, {"error", "lobby_session_changed"}});
        }
        return true;
    }
    if (type == "post_match") return post_match(connection, *player, *message, now);
    if (type.is_string() && lobby_request(type.get_ref<const std::string&>())) {
        return lobby_command(connection, *player, type.get_ref<const std::string&>(), *message, now);
    }
    if (type == "state") {
        auto state = message->find("state");
        if (state == message->end() || !state->is_object()) return false;
        if (!player->verified_name.empty()) (*state)["nickname"] = player->verified_name;
        return advertise(connection, *player, *message, now);
    }
    if (type == "time_ping") {
        const auto token = integer(message->value("token", Json{}), UINT32_MAX);
        if (!token) return false;
        Json pong{{"type", "time_pong"}, {"token", *token}, {"server_time", now}};
        pong["connected_players"] = sessions_.size();
        pong["capacity"] = sessions_.capacity();
        const auto reply = activity_control(player->generation, std::move(pong));
        return reply && send(connection, *reply, true);
    }
    if (type == "activity_leave") return leave_activity(connection, now);
    if (type == "free_roam") return clear_post_match(connection, *player) && enter_public(connection, now);
    if (type != "level_loaded" && type != "hunter_ack" && type != "one_life_event"
#ifdef MULTIPLAYER_SIMULATION
        && type != "simulation_begin" && type != "simulation_ready"
#endif
        && type != "series_sample" && type != "death" && type != "restart_done") return false;
    auto* active_room = room(player->activity);
    return !active_room || active_room->receive(connection, bytes, now);
}

bool GameServer::send_session_message(Connection connection, const Json& message) {
    const auto* session = sessions_.find(connection);
    if (!session) return false;
    const auto packet = activity_control(session->generation, message);
    return packet && send(connection, *packet, true);
}

bool GameServer::clear_post_match(Connection connection, ServerSession& session) {
    const auto group = std::exchange(session.match_group, {});
    if (!std::exchange(session.post_match_notified, false) || !group) return true;
    return send_session_message(connection, {{"type", "post_match_clear"}, {"match", group->activity}});
}

void GameServer::publish_post_match(double now) {
    for (const auto connection : sessions_.connections()) {
        auto& session = *sessions_.find(connection);
        const auto& group = session.match_group;
        if (!group || !group->completed_at) continue;
        if (now - *group->completed_at >= post_match_seconds) {
            clear_post_match(connection, session);
        } else if (!session.post_match_notified) {
            session.post_match_notified = send_session_message(connection, {{"type", "post_match_ready"},
                {"match", group->activity}, {"mode", name(group->mode)}, {"results", group->results}});
        }
    }
}

bool GameServer::post_match(Connection connection, ServerSession& session, const Json& message, double now) {
    const auto id = integer(message.value("match", Json{}), UINT32_MAX);
    const auto group = session.match_group;
    const auto choice = message.value("choice", Json{});
    const auto reject = [&](std::string_view error) {
        return send_session_message(connection, {{"type", "post_match_error"}, {"match", id.value_or(0)}, {"error", error}});
    };
    if (!group || id != group->activity || !group->completed_at
        || now - *group->completed_at >= post_match_seconds) return reject("post_match_expired");
    if (choice != "stay" && choice != "play" && choice != "roam") return reject("post_match_unavailable");
    const auto* current = lobbies_.for_player(session.player);
    const bool search = choice == "play" && !group->custom_lobby && !current;
    if (choice != "roam" && mode_descriptor(group->mode)->client_support
        && (!session.state || !supports_mode(*session.state, group->mode))) return reject("mode_requires_support");
    if (choice == "roam") {
        if (current && current->id != group->lobby) return reject("lobby_membership_changed");
        if (const auto left = lobbies_.leave(session.player, now)) {
            publish_lobby(left);
            if (!send_session_message(connection, {{"type", "lobby_state"}, {"lobby", nullptr}})) return false;
        }
    } else if (!search) {
        if (!session.state) return reject("player_not_ready");
        if (current && current->id != group->lobby) return reject("already_in_lobby");
        const auto* lobby = lobbies_.find(group->lobby);
        if (group->lobby && (!lobby || lobby->members.empty())) return reject("lobby_unavailable");
        if (lobby && (lobby->activity || lobby->settings_revision != group->lobby_revision))
            return reject(lobby->activity ? "lobby_playing" : "lobby_settings_changed");
        if (!current) {
            const auto result = lobby ? lobbies_.join(lobby->id, session.player, *session.state, lobby->invite_code)
                : lobbies_.create({session.player, session.state->name},
                    {"Rematch", group->mode, group->route, group->level, group->capacity, true}, now);
            if (!result.error.empty()) return reject(result.error);
            group->lobby = result.lobby;
        }
        if (choice == "play") {
            const auto error = lobbies_.ready(group->lobby, session.player, group->lobby_revision, true);
            if (!error.empty()) return reject(error);
        }
        publish_lobby(group->lobby);
    }
    if (!enter_public(connection, now)) return false;
    session.match_group.reset();
    session.post_match_notified = false;
    return send_session_message(connection, {{"type", "post_match_done"}, {"match", *id},
        {"next", search ? "search" : choice == "roam" ? "roam" : "lobby"}, {"mode", name(group->mode)}});
}

std::vector<Connection> GameServer::lobby_roster(const PlayerLobby& lobby) const {
    std::vector<Connection> roster;
    for (const auto connection : sessions_.connections()) {
        const auto player = sessions_.find(connection)->player;
        if (std::ranges::find(lobby.members, player, &LobbyMember::player) != lobby.members.end()) {
            roster.push_back(connection);
        }
    }
    return roster;
}

void GameServer::publish_lobby(LobbyId id, Connection requester, const Json& request) {
    const auto* lobby = lobbies_.find(id);
    if (!lobby || lobby->members.empty()) return;
    for (const auto connection : lobby_roster(*lobby)) {
        Json reply{{"type", "lobby_state"}, {"lobby", lobby->snapshot(sessions_.find(connection)->player)}};
        if (connection == requester && !request.is_null()) reply["lobby_request"] = request;
        send_session_message(connection, reply);
    }
}

bool GameServer::lobby_command(Connection connection, ServerSession& session, std::string_view type,
                               const Json& message, double now) {
    const auto request_id = integer(message.value("lobby_request", Json{}), UINT32_MAX);
    const Json request = request_id && *request_id ? Json(*request_id) : Json();
    const auto reply = [&](Json result) {
        if (!request.is_null()) result["lobby_request"] = request;
        return send_session_message(connection, result);
    };
    const auto reject = [&](std::string_view reason) {
        return reply({{"type", "lobby_error"}, {"operation", type}, {"error", reason}});
    };
    const auto joined = [&](LobbyId lobby) {
        if (session.match_group && session.match_group->completed_at && session.match_group->lobby != lobby
            && !clear_post_match(connection, session)) return false;
        publish_lobby(lobby, connection, request);
        return true;
    };
    const auto* current = lobbies_.for_player(session.player);
    if (type == "lobby_list") {
        return reply({{"type", "lobby_directory"}, {"lobbies", lobbies_.listed()},
            {"lobby", current ? current->snapshot(session.player) : Json(nullptr)}});
    }
    if (type == "lobby_create") {
        if (!session.state) return reject("player_not_ready");
        auto settings = read_lobby_settings(message.value("settings", Json{}), sessions_.capacity());
        if (!settings) return reject("invalid_lobby_settings");
#ifdef MULTIPLAYER_SIMULATION
        if (simulation_content_ && !simulation_content_->supports_route(settings->mode, settings->route, settings->level))
            return reject("invalid_lobby_settings");
#endif
        if (!supports_mode(*session.state, settings->mode)) return reject("mode_requires_support");
        const auto result = lobbies_.create({session.player, session.state->name}, std::move(*settings), now);
        if (!result.error.empty()) return reject(result.error);
        return joined(result.lobby);
    }
    if (type == "lobby_join_code") {
        if (!session.state) return reject("player_not_ready");
        const auto token = message.value("code", Json{});
        const auto code = token.is_string() ? normalize_lobby_code(token.get_ref<const std::string&>()) : std::nullopt;
        if (!code) return reject("lobby_unavailable");
        const auto result = lobbies_.join_code(session.player, *session.state, *code);
        if (!result.error.empty()) return reject(result.error);
        return joined(result.lobby);
    }
    const auto id = integer(message.value("lobby", Json{}), UINT32_MAX);
    if (!id || !*id) return reject("invalid_lobby_id");
    if (type == "lobby_join") {
        if (!session.state) return reject("player_not_ready");
        const auto code = message.value("code", Json{});
        const auto invitation = code.is_string() ? normalize_lobby_code(code.get_ref<const std::string&>()) : std::nullopt;
        if (!code.is_null() && !invitation) return reject("lobby_unavailable");
        const auto result = lobbies_.join(*id, session.player, *session.state,
            invitation ? *invitation : std::string_view{});
        if (!result.error.empty()) return reject(result.error);
        return joined(result.lobby);
    }
    if (!current || current->id != *id) return reject("lobby_membership_changed");
    if (type == "lobby_close") {
        const auto roster = lobby_roster(*current);
        const auto error = lobbies_.close(*id, session.player);
        if (!error.empty()) return reject(error);
        bool delivered = true;
        for (const auto member : roster) {
            auto* participant = sessions_.find(member);
            if (!participant) continue;
            delivered = clear_post_match(member, *participant) && delivered;
            const Json state{{"type", "lobby_state"}, {"lobby", nullptr}};
            delivered = (member == connection ? reply(state) : send_session_message(member, state)) && delivered;
        }
        return delivered;
    }
    if (type == "lobby_leave") {
        lobbies_.leave(session.player, now);
        publish_lobby(*id);
        return clear_post_match(connection, session)
            && reply({{"type", "lobby_state"}, {"lobby", nullptr}});
    }
    if (type == "lobby_rotate_code") {
        const auto error = lobbies_.rotate_code(*id, session.player);
        if (!error.empty()) return reject(error);
        publish_lobby(*id, connection, request);
        return true;
    }
    const auto revision = integer(message.value("settings_revision", Json{}), UINT32_MAX);
    if (!revision || !*revision) return reject("invalid_lobby_revision");
    std::string_view error;
    if (type == "lobby_edit") {
        auto settings = read_lobby_settings(message.value("settings", Json{}), sessions_.capacity(),
                                            current->settings.duration_seconds);
        if (!settings) return reject("invalid_lobby_settings");
#ifdef MULTIPLAYER_SIMULATION
        if (simulation_content_ && !simulation_content_->supports_route(settings->mode, settings->route, settings->level))
            return reject("invalid_lobby_settings");
#endif
        const auto mode = settings->mode;
        const bool roster_supports_mode = !mode_descriptor(mode)->client_support
            || std::ranges::all_of(lobby_roster(*current), [&](Connection member) {
                const auto& state = sessions_.find(member)->state;
                return state && supports_mode(*state, mode);
            });
        error = lobbies_.edit(*id, session.player, *revision, std::move(*settings), roster_supports_mode);
    } else if (type == "lobby_ready") {
        const auto ready = message.value("ready", Json{});
        if (!ready.is_boolean()) return reject("invalid_lobby_readiness");
        if (ready == true && (!session.state || !supports_mode(*session.state, current->settings.mode)))
            return reject("mode_requires_support");
        error = lobbies_.ready(*id, session.player, *revision, ready.get<bool>());
    } else if (type == "lobby_start") {
        error = lobbies_.can_start(*current, session.player, *revision);
        if (!error.empty()) return reject(error);
        auto roster = lobby_roster(*current);
        std::erase_if(roster, [&](Connection member) {
            const auto player = sessions_.find(member)->player;
            return !std::ranges::find(current->members, player, &LobbyMember::player)->ready;
        });
        if (roster.size() != static_cast<std::size_t>(std::ranges::count(current->members, true, &LobbyMember::ready)))
            return reject("lobby_membership_changed");
        const auto& settings = current->settings;
        const auto activity = start_match(settings.mode, settings.route, settings.level, roster, now,
                                          MatchFormat::route, current);
        if (!activity) return reject("lobby_match_unavailable");
        lobbies_.started(*id, *activity);
    }
    if (!error.empty()) return reject(error);
    publish_lobby(*id, connection, request);
    return true;
}

bool GameServer::send_scoped(std::uint32_t activity, Connection connection, std::string_view bytes, bool reliable) {
    const auto* player = sessions_.find(connection);
    if (!player || player->activity != activity) return true;
    const auto scoped = bytes.starts_with('J') ? [&]() -> std::optional<std::string> {
        const auto message = read_control(bytes);
        return message ? activity_control(player->generation, *message) : std::nullopt;
    }() : reliable ? activity_stream(player->generation, bytes) : activity_datagram(player->generation, bytes);
    if (!scoped) {
        if (reliable) delivery_failures_.insert(connection);
        return false;
    }
    return send(connection, *scoped, reliable);
}

bool GameServer::send(Connection connection, std::string_view bytes, bool reliable) {
    const auto delivered = transport_.send(connection, bytes, reliable);
    if (!delivered && reliable) delivery_failures_.insert(connection);
    return delivered;
}

std::optional<std::uint32_t> GameServer::abandonable_series(Connection connection, double now) {
    const auto* player = sessions_.find(connection);
    if (!player || player->activity <= 1) return {};
    auto* active_room = room(player->activity);
    if (!active_room || !active_room->can_abandon_series(player->player, now)) return {};
    return player->activity;
}

bool GameServer::left_series(Connection connection, std::uint32_t activity) {
    const auto* player = sessions_.find(connection);
    if (!player || player->activity != activity) return true;
    const auto* active_room = room(activity);
    return !active_room || !active_room->series_connected(player->player);
}

void GameServer::disconnected(Connection connection, double now) {
    const auto* player = sessions_.find(connection);
    const auto lobby = player ? lobbies_.leave(player->player, now) : LobbyId{};
    if (player) if (auto* active_room = room(player->activity)) active_room->disconnected(connection, now);
    sessions_.disconnected(connection);
    delivery_failures_.erase(connection);
    if (lobby) publish_lobby(lobby);
}

void GameServer::tick(double now) {
    if (!std::isfinite(now) || now < 0) return;
    std::vector<std::uint32_t> active_matches;
    for (auto& [id, activity] : activities_) {
        activity->room.tick(now);
        if (id != 1 && activity->room.match_active()) active_matches.push_back(id);
        if (activity->group && activity->room.match_finished() && !activity->group->completed_at) {
            activity->group->completed_at = now;
            activity->group->results = activity->room.completed_match();
        }
    }
    std::erase_if(activities_, [](const auto& entry) { return entry.first != 1 && !entry.second->room.player_count(); });
    for (const auto id : lobbies_.tick(now, active_matches)) publish_lobby(id);
    publish_post_match(now);
    publish_menu_population();
}

void GameServer::publish_menu_population() {
    const auto& public_activity = public_room();
    const auto revision = public_activity.population_revision();
    std::optional<Json> snapshot;
    for (const auto connection : sessions_.connections()) {
        auto* player = sessions_.find(connection);
        if (player->activity || player->menu_population_revision == revision) continue;
        if (!snapshot) snapshot = public_activity.population_snapshot();
        if (send_session_message(connection, *snapshot)) player->menu_population_revision = revision;
    }
}

void GameServer::set_score_sites(std::shared_ptr<const ScoreCatalog> sites) {
    score_sites_ = std::move(sites);
    for (auto& entry : activities_) entry.second->room.set_score_sites(score_sites_);
}

void GameServer::set_hunter_geometry(Json walls, Json immunity) {
    public_room().set_hunter_geometry(walls, immunity);
    walls_ = std::move(walls);
    immunity_ = std::move(immunity);
    geometry_ready_ = true;
    for (auto& [id, activity] : activities_) if (id != 1) activity->room.set_hunter_geometry(walls_, immunity_);
}

Json GameServer::active_matches() const {
    auto matches = Json::array();
    for (const auto& [id, activity] : activities_) {
        if (id == 1 || !activity->room.match_active()) continue;
        auto match = activity->room.match_snapshot();
        if (match.is_null()) continue;
        match["activity"] = id;
        matches.push_back(std::move(match));
    }
    return matches;
}

std::optional<std::uint32_t> GameServer::start_match(Mode mode, Route route, std::size_t level,
                                                  std::span<const Connection> roster, double now, MatchFormat format,
                                                  const PlayerLobby* lobby) {
    const auto* rules = mode_descriptor(mode);
#ifdef MULTIPLAYER_SIMULATION
    if (simulation_content_ && !(format == MatchFormat::series ? simulation_content_->supports_series(mode, level)
        : simulation_content_->supports_route(mode, route, level))) return {};
#endif
    if (!rules || !rules->minimum_round_players
        || (rules->single_map && route != Route::single)) return {};
    if (format == MatchFormat::series && (!matchmaking_map(level) || !queue_roster_size(mode, roster.size()))) return {};
    std::set<Connection> unique(roster.begin(), roster.end());
    if (roster.size() < rules->minimum_players || roster.size() > max_players
        || unique.size() != roster.size() || next_activity_ == UINT32_MAX
        || activities_.size() >= max_activities_ || (rules->hunter_geometry && !geometry_ready_)
        || !std::isfinite(now) || now < 0 || ordered_route(level, route).empty()) return {};
    std::map<Connection, std::uint32_t> previous;
    for (const auto connection : roster) {
        const auto* player = sessions_.find(connection);
        if (!player || !player->state || !player->state->level_control || !supports_mode(*player->state, mode)) return {};
        const auto* previous_room = room(player->activity);
        if (player->activity > 1 && (!previous_room || previous_room->match_active())) return {};
        previous.emplace(connection, player->activity);
    }
    const auto id = next_activity_++;
    auto activity = std::make_unique<Activity>(*this, id);
    activity->room.set_match_rules(match_rules_);
    activity->room.set_score_sites(score_sites_);
    if (geometry_ready_) activity->room.set_hunter_geometry(walls_, immunity_);
    activities_.emplace(id, std::move(activity));
    for (const auto connection : roster) {
        if (!move(connection, id, now)) {
            for (const auto moved : roster) {
                const auto* player = sessions_.find(moved);
                if (player && player->activity == id) move(moved, previous.at(moved), now);
            }
            activities_.erase(id);
            return {};
        }
    }
    auto* match_room = room(id);
    const bool started = match_room->invite_match(mode, route, level, now, format,
        lobby ? std::optional(lobby->settings.duration_seconds) : std::nullopt);
    if (!started) {
        for (const auto connection : roster) move(connection, previous.at(connection), now);
        activities_.erase(id);
        return {};
    }
    auto group = std::make_shared<MatchGroup>(MatchGroup{
        .activity = id, .mode = mode, .route = route, .level = level,
        .capacity = static_cast<unsigned>(roster.size()), .custom_lobby = lobby != nullptr,
        .lobby = lobby ? lobby->id : LobbyId{}, .lobby_revision = lobby ? lobby->settings_revision : 1,
        .completed_at = {}});
    activities_.at(id)->group = group;
    for (const auto connection : roster) {
        auto& player = *sessions_.find(connection);
        player.match_group = group;
        player.post_match_notified = false;
    }
    return id;
}

bool GameServer::public_match_eligible(Connection connection) const {
    const auto* session = sessions_.find(connection);
    if (!session || !session->state || !session->state->level_control || lobbies_.for_player(session->player)) return false;
    const auto activity = activities_.find(session->activity);
    return session->activity <= 1 || (activity != activities_.end() && !activity->second->room.match_active());
}

}