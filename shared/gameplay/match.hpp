#pragma once

#include "levels.hpp"
#include "infection_stage.hpp"
#include "match_duration.hpp"
#include "protocol/protocol.hpp"
#include "series_scoring.hpp"

namespace multiplayer {

enum class MatchPhase { loading, playing, between, results, cancelled };
inline constexpr std::array match_phase_names{"loading", "playing", "between", "results", "cancelled"};
enum class MatchFormat { route, series };
enum class MatchAward { trickster, cube_hunter, fastest, most_wanted, true_hunter, crash_tester,
                        close_call, superspreader };
inline constexpr std::array match_award_names{"trickster", "cube_hunter", "fastest", "most_wanted",
    "true_hunter", "crash_tester", "close_call", "superspreader"};
inline constexpr int result_time_precision = 2;
using SeriesRank = std::array<unsigned, 4>;
SeriesRank series_rank(Mode, unsigned passed, unsigned failures, unsigned points, double elapsed) noexcept;

class Match {
public:
    Match(Mode, Route, std::vector<std::size_t>, std::span<const Member>, std::string id,
          MatchFormat format = MatchFormat::route, std::optional<unsigned> lobby_duration = {},
          PlayerId previous_hunter = 0);
    void load(std::uint32_t sequence, double now);
    bool acknowledge(PlayerId, std::uint32_t sequence, std::string_view error);
    bool presented(PlayerId, std::uint32_t round);
    bool left(PlayerId);
    void playing(const RoundState&, ScoreCounts totals = {});
    void observe_round(const RoundState&);
    void finish_transfer() noexcept;
    void finish_stage(const RoundState&, double now);
    void cancel(std::string_view error);
    bool advance(double now = 0.);
    RoundStart round_start() const;
    PlayerId next_pursuer() const;
    bool series() const noexcept {
        return mode_ != Mode::infection
            && (rotates_pursuer() || format_ == MatchFormat::series || (lobby_duration_ && route_ == Route::single));
    }
    void observe_running_round() noexcept { series_started_ = format_ == MatchFormat::series; }
    bool can_abandon(PlayerId id) const { return series_started_ && active() && participates(id); }
    std::optional<double> match_deadline() const noexcept;
    void award(PlayerId, unsigned points);
    void record_score(PlayerId, ScoreCounts);

    bool connected(PlayerId id) const;
    bool participates(PlayerId) const;
    bool loaded() const;
    bool active() const noexcept { return phase_ != MatchPhase::results && phase_ != MatchPhase::cancelled; }
    Mode mode() const noexcept { return mode_; }
    PlayerId hunter() const noexcept { return hunter_; }
    MatchPhase phase() const noexcept { return phase_; }
    std::uint32_t sequence() const noexcept { return sequence_; }
    std::size_t level() const noexcept { return levels_[index_ % levels_.size()]; }
    double deadline() const noexcept { return deadline_; }
    std::string_view error() const noexcept { return error_; }
    Json snapshot() const;
    std::string_view id() const noexcept { return id_; }
    Json transfer() const;

private:
    struct AwardStats {
        ScoreCounts score;
        unsigned fastest_rounds{}, runner_finishes{}, captures{}, deaths{}, infections{};
    };

    struct Player {
        std::string nickname;
        Life life = Life::waiting;
        unsigned passed{};
        unsigned points{};
        unsigned failures{};
        unsigned pursuer_rounds{};
        AwardStats awards;
        ScoreCounts collected;
        double elapsed{};
        bool connected = true;
        bool loaded = false;
        bool presented = false;
        bool infected = false;
        std::string error;
    };
    std::size_t eligible_players() const;
    void settle_short_roster();
    void finish_series_round(const RoundState&, double now);
    void finish_infection_stage(const RoundState&, double now);
    void record_round_awards(const RoundState&);
    std::map<PlayerId, MatchAward> select_awards(const std::optional<SeriesRank>& best, unsigned leaders) const;
    PlayerId close_runner_up(const SeriesRank& best) const;
    void finish_at_limit() noexcept;
    bool enough_players() const;
    bool rotates_pursuer() const noexcept;
    SeriesRank ranking(const Player&) const noexcept;
    void finish(std::string_view outcome) noexcept;

    Mode mode_;
    Route route_;
    MatchFormat format_;
    std::vector<PlayerId> pursuer_order_;
    std::vector<std::size_t> levels_;
    std::map<PlayerId, Player> players_;
    std::string id_;
    std::string error_;
    std::string_view outcome_;
    MatchPhase phase_ = MatchPhase::loading;
    PlayerId hunter_{};
    std::uint32_t sequence_{};
    std::uint32_t round_{};
    std::size_t index_{};
    double deadline_{};
    double started_at_{};
    ScoreCounts totals_;
    bool series_started_{};
    double transition_at_{};
    std::optional<unsigned> lobby_duration_;
    double infection_time_remaining_;
    std::optional<InfectionStage> infection_stage_;
};

}