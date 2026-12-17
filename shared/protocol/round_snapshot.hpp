#pragma once

#include "gameplay/match.hpp"

namespace multiplayer {

enum class RoundRole { runner, hunter, infected };
enum class HunterAbility { none, shoot, unknown };

struct RoundPlayer {
    std::string nickname;
    Life life{};
    bool connected = true;
    bool prepared{};
    std::optional<double> release_at;
    std::optional<double> elapsed;
    std::optional<RoundRole> role;
    std::optional<std::uint32_t> catch_command;
    std::optional<double> caught_at;
    std::optional<double> infectious_at;
    PlayerId infected_by{};
    std::optional<double> run_bonus;

    bool infected() const noexcept { return role == RoundRole::infected; }
};

struct MatchPlayerSnapshot {
    std::string nickname;
    std::optional<Life> life;
    bool connected = true;
    bool infected{};
    std::string result;
    std::optional<MatchAward> award;
    unsigned passed{}, points{}, failures{};
    std::optional<double> elapsed;
};

struct MatchSnapshot {
    Mode mode = Mode::free_roam;
    MatchPhase phase = MatchPhase::loading;
    Route route = Route::single;
    std::uint32_t index{}, total{};
    PlayerId hunter{};
    bool series{};
    bool return_to_lobby{};
    std::optional<double> ends_at;
    std::optional<double> remaining;
    std::string outcome;
    std::map<PlayerId, MatchPlayerSnapshot> players;
    std::string id;

    const MatchPlayerSnapshot* participant(PlayerId player_id) const noexcept;
};

inline constexpr std::size_t hunter_projectile_limit = 16;

struct HunterShot {
    Point origin{};
    double stamp{}, end{};
    int direction{};
};

struct HunterHandCharge {
    PlayerId target{};
    std::uint32_t serial{};
    double started_at{};
    bool shooting{};
};

struct HunterHit {
    std::uint32_t serial{};
    std::optional<double> stamp;
};

struct HunterAbilities {
    HunterAbility kind = HunterAbility::unknown;
    std::uint32_t serial{};
    bool fired{};
    double shot_ready_at{}, shot_cooldown = 3.;
    std::map<PlayerId, HunterHit> hits;
    std::vector<HunterShot> shots;

    const HunterHit* hit(PlayerId id) const noexcept;
};

struct HunterSnapshot {
    PlayerId hunter{};
    double catch_radius{}, catch_height_factor{};
    bool runner_crouch{}, runner_crouch_grounded{}, runner_crouch_full{};
    std::optional<HunterHandCharge> hand_charge;
    std::optional<HunterAbilities> abilities;
};

struct InfectionSnapshot {
    double speed_bonus{};
    std::optional<double> exit_closed_at;
    std::optional<double> expires_at;
};

struct RoundSnapshot {
    Mode mode = Mode::free_roam;
    Phase phase = Phase::idle;
    std::uint32_t round{}, revision{};
    std::string level;
    std::optional<double> start_at;
    Outcome outcome = Outcome::pending;
    std::optional<Mode> selected_mode;
    std::map<PlayerId, RoundPlayer> players;
    std::optional<MatchSnapshot> match;
    std::optional<HunterSnapshot> hunter;
    std::optional<InfectionSnapshot> infection;
    std::optional<std::string> session;
    std::string simulation_resources;
    bool simulation_required{};

    bool shows_gameplay_hud() const noexcept {
        return (phase == Phase::preparing || phase == Phase::countdown || phase == Phase::running)
            && (!match || match->phase == MatchPhase::playing);
    }

    const RoundPlayer* participant(PlayerId id) const noexcept;

    RoundRole presentation_role(PlayerId id) const noexcept {
        if (!active(phase) && !(simulation_required && phase == Phase::results)) return RoundRole::runner;
        if (hunter && hunter->hunter == id) return RoundRole::hunter;
        const auto* member = infection ? participant(id) : nullptr;
        return member && member->infected() ? RoundRole::infected : RoundRole::runner;
    }
};

Json round_snapshot(const RoundState& state, std::string_view session);
std::optional<RoundSnapshot> decode_round_snapshot(const Json& value);
std::optional<MatchSnapshot> decode_match_snapshot(const Json& value, Mode fallback = Mode::free_roam);

}