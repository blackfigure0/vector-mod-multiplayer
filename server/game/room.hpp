#pragma once

#include "gameplay/hunter.hpp"
#include "protocol/round_snapshot.hpp"
#include "replication/replication.hpp"
#include "gameplay/series_scoring.hpp"
#include "network/transport.hpp"
#ifdef MULTIPLAYER_SIMULATION
#include "simulation_server.hpp"
#endif

#include <map>
#include <string_view>

namespace multiplayer {

class Room {
public:

    explicit Room(Transport& transport, unsigned capacity = max_players);
#ifdef MULTIPLAYER_SIMULATION
    void set_simulation(std::shared_ptr<const SimulationContent> content);
#endif
    bool receive(Connection, std::string_view bytes, double now);
    void disconnected(Connection, double now);
    void tick(double now);
    void set_match_rules(MatchRules rules) { round_.configure(rules); }
    void set_score_sites(std::shared_ptr<const ScoreCatalog> sites) { series_scoring_.set_sites(std::move(sites)); }
    void set_hunter_geometry(Json walls, Json immunity);
    bool start(Mode mode, std::string_view level, double now);
    bool start_match(Mode mode, Route route, std::size_t level, double now);
    bool invite_match(Mode mode, Route route, std::size_t level, double now, MatchFormat format = MatchFormat::route,
                      std::optional<unsigned> lobby_duration = {});
    bool select_match(Mode mode, Route route, std::size_t level, double now);
    void schedule_match(Mode mode, Route route, std::size_t level, unsigned minimum_players);
    bool restart_match(double now);
    bool join(Connection, PlayerId, unsigned appearance);

    [[nodiscard]] std::size_t player_count() const noexcept { return peers_.size(); }
    [[nodiscard]] const RoundState& round() const noexcept { return round_.state(); }
    [[nodiscard]] Json match_snapshot() const;
    bool can_abandon_series(PlayerId, double now);
    bool series_connected(PlayerId id) const { return match_ && match_->series() && match_->connected(id); }
    [[nodiscard]] bool match_active() const noexcept { return active(round_.state().phase) || (match_ && match_->active()); }
    [[nodiscard]] bool match_finished() const noexcept { return match_ && !match_->active(); }
    [[nodiscard]] std::uint32_t population_revision() const noexcept { return population_revision_; }
    Json population_snapshot() const;
    Json completed_match() const;

private:
    struct Peer {
        PlayerId id{};
        PlayerState state;
        std::optional<std::pair<std::uint32_t, std::uint32_t>> last_pose;
        std::uint32_t population_sent{};
        std::optional<double> visual_deadline;
        bool automatic_match_eligible = true;
    };

    struct MatchSelection {
        Mode mode;
        Route route;
        std::size_t level;
        unsigned minimum_players = 0;
        MatchFormat format = MatchFormat::route;
        std::optional<unsigned> lobby_duration = {};
    };
    bool begin_match(MatchSelection, double now, bool replace);
    bool level_loading() const noexcept;
    void repeat_match(double now);
    bool update_state(Peer&, const Json&, double now);
    bool round_event(const Peer&, const Json&, double now);
    bool score_sample(const Peer&, const Json&, double now);
    bool route_pose(Peer&, std::string_view bytes, double now);
    void announce(const Peer&);
    void send_population(Connection, Peer&);
    void publish_round();
    void publish_transfer();
    void load_stage(double now);
    void tick_match(double now);
    void depart_participant(PlayerId, double now);
    bool start_round(Mode, std::string_view level, std::span<const Member>, double now,
                     PlayerId hunter = 0, const RoundStart& plan = {});
    Json snapshot() const;
    bool send_control(Connection, std::string_view);
#ifdef MULTIPLAYER_SIMULATION
    void synchronize_simulation();
    std::unique_ptr<SimulationServer> simulation_;
#endif

    Transport& transport_;
    unsigned capacity_;
    std::map<Connection, Peer> peers_;
    Round round_;
    Hunt hunt_;
    std::optional<Match> match_;
    SeriesScoring series_scoring_;
    std::uint32_t load_sequence_{};
    std::string session_;
    std::optional<MatchSelection> selection_;
    std::optional<double> repeat_at_;
    std::optional<Json> previous_results_;
    unsigned retries_{};
    std::uint32_t published_round_{};
    std::uint32_t population_revision_ = 1;
    double next_population_{};
    Json population_ = Json::array();
};

}