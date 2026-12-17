#pragma once

#include "modes.hpp"
#include "release_schedule.hpp"

#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace multiplayer {

enum class Phase { idle, countdown, running, stopping, results, cancelled, preparing };
enum class Life { waiting, running, dead, finished, left, caught, survived };
enum class Event { prepared, released, dead, finished, left, failed };
enum class Outcome { pending, defeat, success, interrupted, hunter_dead, hunter_finished, runners_done,
                     infected_win, survivors_win, hunter_left };

struct Member {
    PlayerId id{};
    std::string nickname;
    std::string level;
    bool one_life{};
    bool hunter{};
    bool infection{};
};

struct Participant {
    std::string nickname;
    Life life = Life::waiting;
    bool prepared{};
    double release_at{};
    double last_contact{};
    std::optional<double> elapsed;
    std::optional<double> finished_at;
    std::optional<double> caught_at;
    std::optional<double> infectious_at;
    PlayerId infected_by{};
    bool confirmed_capture{};
    bool confirmed_infection{};
    bool catching_up{};
    std::optional<double> opening_gap;
};

struct MatchRules {
    double last_map_seconds = 180.;
    double first_map_speed = 1.1;
    double later_map_speed = 1.2;
    double ramp_progress = .7;
    double fallback_ramp_seconds = 30.;
    double recovery_speed = .9;
    double survivor_speed = 1.2;
    double recovery_seconds = 3.5;
    double gap_players = 3.;
    double rear_reach_players = 3.;
    double pursuit_distance = 900.;
    double pursuit_spacing = 150.;
    double pursuit_max_speed = 1.2;
    double player_width = 150.;
};

struct RoundState {
    Mode mode = Mode::free_roam;
    Phase phase = Phase::idle;
    Outcome outcome = Outcome::pending;
    std::uint32_t round{};
    std::uint32_t revision{};
    std::string level;
    std::string error;
    double start_at{};
    double stop_at{};
    std::optional<double> expires_at;
    std::optional<double> exit_closed_at;
    PlayerId hunter{};
    PlayerId team_failure{};
    float maximum_bonus = .2f;
    float stage_bonus{};
    float recovery_speed{};
    float survivor_bonus{};
    double contact_resume{};
    std::map<PlayerId, Participant> players;
};

struct InfectionTrack {
    double start_x;
    double finish_x;
};

struct RoundStart {
    std::optional<ReleaseSchedule> releases;
    std::vector<PlayerId> infected;
    std::optional<double> infection_seconds;
    bool await_preparation{};
    std::optional<InfectionTrack> infection_track;
};

class Round {
public:
    bool start(Mode mode, std::string_view level, std::span<const Member> members,
               double now, PlayerId hunter = 0, const RoundStart& plan = {});
    bool event(PlayerId player, std::uint32_t round, Event event, double now,
               double occurred_at = 0, double elapsed = 0);
    bool caught(PlayerId runner, double now);
    bool infect(PlayerId source, PlayerId target, double now);
    void discard_pending_infections(PlayerId player);
    bool contact(PlayerId player, double stamp, double now);
    void configure(MatchRules rules) { rules_ = rules; }
    void tick(double now, std::optional<double> deadline = {});
    void update_recovery(double now, double gap);
    const MatchRules& rules() const noexcept { return rules_; }
    void update_pursuit(const std::map<PlayerId, double>& positions);
    double recovery_gap() const { return rules_.gap_players * rules_.player_width; }
    std::vector<PlayerId> unresponsive_players(double now) const;
    void clear() noexcept;
    void cancel(std::string_view reason);
    void touch() noexcept { ++state_.revision; }

    [[nodiscard]] const RoundState& state() const noexcept { return state_; }

private:
    struct StageResult {
        Life life;
        double stamp;
    };
    void schedule_releases(double start_at);
    void settle_infection_stage(double now);
    void apply_stage_result(PlayerId, const StageResult&);
    void finish_infection_stage(double cutoff);
    bool can_infect(PlayerId source, PlayerId target, double stamp) const;
    void apply_infection(PlayerId source, PlayerId target, double stamp, double now);
    bool awaiting_stage_result(PlayerId, double now) const;
    void finish_if_ready(double now);
    void stop_chase(Outcome outcome, double now);
    void stop_unfinished_attempts(double now);
    void advance_infection_ramp(double fraction);
    MatchRules rules_;
    std::optional<InfectionTrack> infection_track_;
    double ramp_limit_{};
    double recover_until_{};
    RoundState state_;
    ReleaseSchedule releases_;
    std::map<PlayerId, StageResult> stage_results_;
    std::map<std::pair<PlayerId, PlayerId>, double> stage_contacts_;
    std::optional<double> infection_seconds_;
    double prepare_by_{};
    PlayerId previous_hunter_{};
    double ends_at_{};
};

bool terminal(Life life) noexcept;
bool active(Phase phase) noexcept;
float infection_speed_bonus(const RoundState& state) noexcept;
float infection_run_bonus(const RoundState& state, const Participant& member) noexcept;
std::string_view name(Phase phase) noexcept;
std::string_view name(Life life) noexcept;
std::string_view name(Outcome outcome) noexcept;

inline constexpr double countdown_seconds = 2.;
inline constexpr double hunter_delay = 1.5;
inline constexpr double infected_delay = 1.;
inline constexpr double infection_incubation = .75;
inline constexpr double team_death_window = .150;

}