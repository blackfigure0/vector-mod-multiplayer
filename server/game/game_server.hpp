#pragma once

#include "protocol/activity_wire.hpp"
#include "gameplay/lobbies.hpp"
#include "server_sessions.hpp"
#include "gameplay/series_scoring.hpp"

#include <memory>
#include <set>

namespace multiplayer {

class GameServer {
public:
    GameServer(Transport&, unsigned capacity = server_capacity_limit, std::string instance = {});
    ~GameServer();
    GameServer(const GameServer&) = delete;
    GameServer& operator=(const GameServer&) = delete;

    SessionAdmission join(Connection, std::string identity, unsigned appearance, std::string verified_name = {});
    bool receive(Connection, std::string_view, double now);
    void disconnected(Connection, double now);
    void tick(double now);
    bool enter_public(Connection, double now);
    bool leave_activity(Connection, double now);
    std::optional<std::uint32_t> start_match(Mode, Route, std::size_t level, std::span<const Connection>, double now,
                                             MatchFormat format = MatchFormat::route, const PlayerLobby* lobby = nullptr);
    void set_match_rules(MatchRules rules) { match_rules_ = rules; }
    void set_score_sites(std::shared_ptr<const ScoreCatalog> sites);
    void set_hunter_geometry(Json walls, Json immunity);
#ifdef MULTIPLAYER_SIMULATION
    void set_simulation(std::shared_ptr<const SimulationContent> content);
#endif
    Room& public_room();
    Room* room(std::uint32_t activity);
    ServerSession* session(Connection connection) { return sessions_.find(connection); }
    const ServerSession* session(Connection connection) const { return sessions_.find(connection); }
    std::vector<Connection> connections() const { return sessions_.connections(); }
    std::size_t player_count() const noexcept { return sessions_.size(); }
    std::size_t activity_count() const noexcept { return activities_.size(); }
    Json public_lobbies() const { return lobbies_.listed(); }
    Json active_matches() const;
    std::vector<LobbyInvitation> lobby_invitations() const { return lobbies_.invitations(); }
    bool public_match_eligible(Connection) const;
    std::optional<std::uint32_t> abandonable_series(Connection, double now);
    bool left_series(Connection, std::uint32_t activity);
    bool hunter_available() const noexcept { return geometry_ready_; }
    std::vector<Connection> delivery_failures() const { return {delivery_failures_.begin(), delivery_failures_.end()}; }

private:
    struct Activity;
    bool move(Connection, std::uint32_t activity, double now);
    bool advertise(Connection, ServerSession&, const Json&, double now);
    bool post_match(Connection, ServerSession&, const Json&, double now);
    bool clear_post_match(Connection, ServerSession&);
    void publish_post_match(double now);
    void publish_menu_population();
    bool lobby_command(Connection, ServerSession&, std::string_view type, const Json&, double now);
    bool send_session_message(Connection, const Json&);
    void publish_lobby(LobbyId, Connection requester = {}, const Json& request = {});
    std::vector<Connection> lobby_roster(const PlayerLobby&) const;
    bool send_activity(Connection, const ServerSession&);
    bool send_scoped(std::uint32_t activity, Connection, std::string_view, bool reliable);
    bool send(Connection, std::string_view, bool reliable);

    Transport& transport_;
    ServerSessions sessions_;
    Lobbies lobbies_;
    std::string instance_;
    std::map<std::uint32_t, std::unique_ptr<Activity>> activities_;
    std::uint32_t next_activity_ = 2;
    std::size_t max_activities_;
    bool geometry_ready_{};
#ifdef MULTIPLAYER_SIMULATION
    std::shared_ptr<const SimulationContent> simulation_content_;
#endif
    MatchRules match_rules_;
    std::shared_ptr<const ScoreCatalog> score_sites_;
    Json walls_, immunity_;
    std::set<Connection> delivery_failures_;
};

}