#include "match.hpp"
#include "protocol/route_wire.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>
#include <random>

namespace multiplayer {
namespace {

constexpr double series_seconds = 300.;
constexpr double transition_seconds = 2.;
constexpr unsigned success_points = 10 * collectible_points;
constexpr unsigned fastest_round_points = collectible_points;
constexpr unsigned close_call_points = 2 * collectible_points;

static_assert(success_points / (max_players - 1) > collectible_points,
              "A confirmed capture must outweigh a cube or trick at maximum capacity");


bool different_displayed_times(double fastest, double second) {
    std::array<char, 32> first_text{}, second_text{};
    const auto first = std::to_chars(first_text.data(), first_text.data() + first_text.size(), fastest,
        std::chars_format::fixed, result_time_precision);
    const auto next = std::to_chars(second_text.data(), second_text.data() + second_text.size(), second,
        std::chars_format::fixed, result_time_precision);
    return first.ec == std::errc{} && next.ec == std::errc{} && first_text != second_text;
}

}

Match::Match(Mode mode, Route route, std::vector<std::size_t> levels, std::span<const Member> members,
             std::string id, MatchFormat format, std::optional<unsigned> lobby_duration, PlayerId previous_hunter)
    : mode_(mode), route_(route), format_(format), levels_(std::move(levels)), id_(std::move(id)),
      lobby_duration_(lobby_duration), infection_time_remaining_(lobby_duration.value_or(default_lobby_duration)) {
    if (levels_.empty()) throw std::invalid_argument("Match requires at least one level");
    for (const auto& member : members) {
        Player player;
        player.nickname = member.nickname;
        players_.emplace(member.id, std::move(player));
        if (rotates_pursuer()) pursuer_order_.push_back(member.id);
    }
    if (!pursuer_order_.empty()) {
        std::mt19937 random(std::random_device{}());
        std::ranges::shuffle(pursuer_order_, random);
        if (pursuer_order_.front() == previous_hunter && pursuer_order_.size() > 1)
            std::swap(pursuer_order_.front(), pursuer_order_.back());
    }
}

void Match::load(std::uint32_t sequence, double now) {
    phase_ = MatchPhase::loading;
    sequence_ = sequence;
    deadline_ = now + 20.;
    for (auto& [id, player] : players_) {
        player.loaded = player.presented = false;
        player.error.clear();
    }
}

bool Match::acknowledge(PlayerId id, std::uint32_t sequence, std::string_view error) {
    const auto player = players_.find(id);
    if (phase_ != MatchPhase::loading || sequence != sequence_ || player == players_.end()
        || player->second.loaded || !player->second.connected) {
        return false;
    }
    player->second.loaded = error.empty();
    if (!error.empty()) {
        player->second.error = error;
        cancel("A participant failed to load the level.");
    }
    return true;
}

bool Match::presented(PlayerId id, std::uint32_t round) {
    const auto player = players_.find(id);
    if (phase_ != MatchPhase::between || round != round_ || player == players_.end()
        || !player->second.connected || player->second.presented) {
        return false;
    }
    player->second.presented = true;
    return true;
}

bool Match::loaded() const {
    return phase_ == MatchPhase::loading && std::ranges::all_of(players_, [](const auto& entry) {
        return !entry.second.connected || entry.second.loaded;
    });
}

bool Match::participates(PlayerId id) const {
    const auto player = players_.find(id);
    return player != players_.end() && player->second.connected && player->second.life == Life::waiting;
}

bool Match::connected(PlayerId id) const {
    const auto player = players_.find(id);
    return player != players_.end() && player->second.connected;
}

std::size_t Match::eligible_players() const {
    return static_cast<std::size_t>(std::ranges::count_if(players_, [this](const auto& entry) {
        return participates(entry.first);
    }));
}

void Match::settle_short_roster() {
    const auto eligible = eligible_players();
    if (mode_ == Mode::infection) {
        if (!infection_stage_) {
            if (!enough_players()) cancel("Not enough players to start Infection.");
            return;
        }
        const auto participates_as = [this](bool infected) {
            return std::ranges::any_of(players_, [&](const auto& entry) {
                return participates(entry.first) && entry.second.infected == infected;
            });
        };
        if (!eligible) cancel("All participants left.");
        else if (!participates_as(false)) finish("infected_win");
        else if (!participates_as(true)) finish("survivors_win");
        return;
    }
    if (series()) {
        if (!enough_players() || (rotates_pursuer() && !next_pursuer())) finish(eligible ? "series_complete" : "defeat");
        return;
    }
    if (!eligible) {
        finish("defeat");
    }
}

bool Match::left(PlayerId id) {
    const auto player = players_.find(id);
    if (!active() || player == players_.end() || !player->second.connected) return false;
    player->second.connected = false;
    if (series() || player->second.life == Life::waiting) player->second.life = Life::left;
    if (phase_ == MatchPhase::loading || phase_ == MatchPhase::between) settle_short_roster();
    return true;
}

void Match::playing(const RoundState& round, ScoreCounts totals) {
    totals_ = totals;
    for (auto& [id, player] : players_) player.collected = {};
    phase_ = MatchPhase::playing;
    if (mode_ == Mode::hunter) hunter_ = round.hunter;
    round_ = round.round;
    observe_round(round);
}

void Match::observe_round(const RoundState& round) {
    if (phase_ == MatchPhase::playing && round.round == round_ && !started_at_ && round.start_at
        && mode_ != Mode::infection && !rotates_pursuer() && (series() || lobby_duration_)) {
        started_at_ = round.start_at;
        if (mode_ == Mode::versus)
            for (const auto& [id, player] : round.players) started_at_ = std::max(started_at_, player.release_at);
    }
}

std::optional<double> Match::match_deadline() const noexcept {
    if (!started_at_) return {};
    return started_at_ + (lobby_duration_ ? *lobby_duration_ : series_seconds);
}

void Match::finish_at_limit() noexcept {
    if (!series()) {
        for (auto& [id, player] : players_) {
            if (player.connected && player.life == Life::waiting) player.life = Life::survived;
        }
    }
    finish(lobby_duration_ ? "time_limit" : "series_complete");
}

bool Match::enough_players() const {
    return eligible_players() >= std::max(2u, mode_descriptor(mode_)->minimum_players);
}

bool Match::rotates_pursuer() const noexcept {
    return mode_ == Mode::hunter;
}

RoundStart Match::round_start() const {
    RoundStart plan;
    if (mode_ != Mode::infection) return plan;
    plan.infection_seconds = infection_time_remaining_;
    if (infection_stage_) {
        plan.releases = infection_stage_->releases;
        for (const auto id : infection_stage_->infected) {
            if (participates(id)) plan.infected.push_back(id);
        }
    }
    return plan;
}

PlayerId Match::next_pursuer() const {
    for (const auto id : pursuer_order_) {
        if (participates(id) && !players_.at(id).pursuer_rounds) return id;
    }
    return {};
}

void Match::award(PlayerId id, unsigned points) {
    if ((series() || mode_ == Mode::infection) && phase_ == MatchPhase::playing && connected(id))
        players_.at(id).points += points;
}

void Match::record_score(PlayerId id, ScoreCounts confirmed) {
    if (phase_ != MatchPhase::playing || !connected(id)) return;
    auto& player = players_.at(id);
    player.collected.cubes += confirmed.cubes;
    player.collected.tricks += confirmed.tricks;
    player.awards.score.cubes += confirmed.cubes;
    player.awards.score.tricks += confirmed.tricks;
    player.points += confirmed.points();
}

void Match::record_round_awards(const RoundState& round) {
    PlayerId fastest{};
    std::optional<double> best_time, second_time;
    for (const auto& [id, stage] : round.players) {
        auto& player = players_.at(id);
        if (stage.life == Life::finished && player.connected)
            player.points += player.collected.completion_bonus(totals_);
        auto& stats = player.awards;
        if (stage.life == Life::dead) ++stats.deaths;
        if (stage.confirmed_capture) ++players_.at(round.hunter).awards.captures;
        if (stage.confirmed_infection) ++players_.at(stage.infected_by).awards.infections;
        if (stage.life != Life::finished || id == round.hunter || stage.infectious_at) continue;
        ++stats.runner_finishes;
        if (!connected(id) || !stage.elapsed || !std::isfinite(*stage.elapsed) || *stage.elapsed <= 0.) continue;
        const auto elapsed = *stage.elapsed;
        if (!best_time || elapsed < *best_time) {
            second_time = best_time;
            fastest = id;
            best_time = elapsed;
        } else if (!second_time || elapsed < *second_time) {
            second_time = elapsed;
        }
    }
    if (best_time && second_time && different_displayed_times(*best_time, *second_time)) {
        ++players_.at(fastest).awards.fastest_rounds;
        if (mode_ != Mode::team || round.outcome == Outcome::success) award(fastest, fastest_round_points);
    }
}

void Match::finish_series_round(const RoundState& round, double now) {
    unsigned captures = 0;
    for (const auto& [id, stage] : round.players) {
        auto& player = players_.at(id);
        if (stage.confirmed_capture) ++captures;
        if (stage.life == Life::finished) ++player.passed;
        if (mode_ != Mode::versus || stage.life == Life::finished) player.elapsed += stage.elapsed.value_or(0);
        if (round.team_failure == id) ++player.failures;
        if (rotates_pursuer() && id == round.hunter) ++player.pursuer_rounds;
        if (!player.connected) continue;
        if (mode_ == Mode::hunter && id == hunter_) {
            continue;
        } else if ((stage.life == Life::finished && (mode_ != Mode::team || round.outcome == Outcome::success))
            || (mode_ == Mode::hunter && stage.life == Life::survived
                && (round.outcome == Outcome::hunter_left || round.outcome == Outcome::hunter_dead))) {
            player.points += success_points;
        }
    }
    if (mode_ == Mode::hunter && round.players.size() > 1) {
        const auto runners = static_cast<unsigned>(round.players.size() - 1);
        award(hunter_, success_points * captures / runners);
    }
    if (const auto deadline = match_deadline(); deadline && now >= *deadline) {
        finish_at_limit();
    } else if (!enough_players() || (rotates_pursuer() && !next_pursuer())) {
        finish("series_complete");
    } else {
        phase_ = MatchPhase::between;
        transition_at_ = now + transition_seconds;
        deadline_ = now + 8.;
    }
}

SeriesRank series_rank(Mode mode, unsigned passed, unsigned failures, unsigned points, double elapsed) noexcept {
    if (mode == Mode::versus) {
        const auto milliseconds = std::round(elapsed * 1000.);
        const auto time = std::isfinite(milliseconds) ? std::clamp(milliseconds, 0., double(UINT32_MAX)) : double(UINT32_MAX);
        return {passed, UINT32_MAX - failures, points, UINT32_MAX - static_cast<unsigned>(time)};
    }
    if (mode == Mode::team) return {UINT32_MAX - failures, passed, points};
    if (mode == Mode::one_life) return {0, passed, points};
    return {0, 0, points};
}

SeriesRank Match::ranking(const Player& player) const noexcept {
    return series_rank(mode_, player.passed, mode_ == Mode::versus ? player.awards.deaths : player.failures,
                       player.points, player.elapsed);
}

PlayerId Match::close_runner_up(const SeriesRank& best) const {
    PlayerId runner_up{};
    std::optional<unsigned> second_points;
    for (const auto& [id, player] : players_) {
        if (!player.connected) continue;
        const auto rank = ranking(player);
        if (rank[0] != best[0] || rank[1] != best[1] || rank[2] >= best[2]
            || best[2] - rank[2] > close_call_points) continue;
        if (!second_points || rank[2] > *second_points) {
            runner_up = id;
            second_points = rank[2];
        } else if (rank[2] == *second_points) {
            runner_up = 0;
        }
    }
    return runner_up;
}

std::map<PlayerId, MatchAward> Match::select_awards(const std::optional<SeriesRank>& best, unsigned leaders) const {
    std::map<PlayerId, MatchAward> awards;
    const auto grant = [&](MatchAward title, unsigned minimum, auto count) {
        PlayerId leader{};
        unsigned highest = minimum - 1;
        for (const auto& [id, player] : players_) {
            if (!player.connected) continue;
            const auto value = count(player.awards);
            if (value > highest) {
                leader = id;
                highest = value;
            } else if (value == highest) {
                leader = 0;
            }
        }
        if (leader && (!best || ranking(players_.at(leader)) != *best)) awards.try_emplace(leader, title);
    };
    if (mode_ == Mode::infection)
        grant(MatchAward::superspreader, 2, [](const AwardStats& stats) { return stats.infections; });
    if (mode_ == Mode::hunter) {
        const auto first = std::ranges::find_if(players_, [](const auto& entry) { return entry.second.connected; });
        if (series() && first != players_.end() && first->second.pursuer_rounds
            && std::ranges::all_of(players_, [&](const auto& entry) {
                return !entry.second.connected || entry.second.pursuer_rounds == first->second.pursuer_rounds;
            })) {
            grant(MatchAward::true_hunter, 1, [](const AwardStats& stats) { return stats.captures; });
        }
        grant(MatchAward::most_wanted, 1, [](const AwardStats& stats) { return stats.runner_finishes; });
    }
    grant(MatchAward::fastest, 1, [](const AwardStats& stats) { return stats.fastest_rounds; });
    grant(MatchAward::trickster, 2, [](const AwardStats& stats) { return stats.score.tricks; });
    grant(MatchAward::cube_hunter, 3, [](const AwardStats& stats) { return stats.score.cubes; });
    grant(MatchAward::crash_tester, 2, [](const AwardStats& stats) { return stats.deaths; });
    if (best && leaders == 1) {
        if (const auto runner_up = close_runner_up(*best)) awards.try_emplace(runner_up, MatchAward::close_call);
    }
    return awards;
}

void Match::finish_transfer() noexcept {
    finish("success");
}

void Match::finish_infection_stage(const RoundState& round, double now) {
    const auto deadline = round.expires_at.value_or(round.start_at + infection_time_remaining_);
    infection_time_remaining_ = std::clamp(deadline - round.stop_at, 0., infection_time_remaining_);
    const bool match_finished = round.outcome != Outcome::pending || infection_time_remaining_ == 0.;
    std::vector<InfectionFinish> finishers;
    for (const auto& [id, stage] : round.players) {
        auto& player = players_.at(id);
        player.infected = stage.infectious_at.has_value();
        player.elapsed += stage.elapsed.value_or(0.);
        if (stage.life == Life::finished) ++player.passed;
        if (stage.infected_by) award(stage.infected_by, success_points);
        if (!player.connected || stage.life == Life::left) continue;
        if (!player.infected && stage.life == Life::finished) award(id, success_points);
        finishers.push_back({id, player.infected, stage.finished_at});
        player.life = match_finished ? stage.life : Life::waiting;
    }
    if (round.outcome != Outcome::pending) {
        finish(name(round.outcome));
    } else if (infection_time_remaining_ == 0.) {
        finish("survivors_win");
    } else {
        infection_stage_ = infection_next_stage(finishers);
        settle_short_roster();
        if (!active()) return;
        phase_ = MatchPhase::between;
        transition_at_ = now;
        deadline_ = now + 8.;
    }
}

void Match::finish_stage(const RoundState& round, double now) {
    if (phase_ != MatchPhase::playing) return;
    record_round_awards(round);
    if (mode_ == Mode::infection) {
        finish_infection_stage(round, now);
        return;
    }
    if (series()) {
        finish_series_round(round, now);
        return;
    }
    for (const auto& [id, stage] : round.players) {
        auto& player = players_.at(id);
        if (stage.life == Life::dead || stage.life == Life::caught || stage.life == Life::left) {
            player.life = stage.life;
        }
        if (stage.life == Life::finished) ++player.passed;
        player.elapsed += stage.elapsed.value_or(0);
    }
    if (const auto deadline = match_deadline(); deadline && now >= *deadline) {
        finish_at_limit();
    } else if (mode_ == Mode::team && round.outcome == Outcome::defeat) {
        finish("defeat");
    } else if (!eligible_players()) {
        finish("defeat");
    } else if (!lobby_duration_ && index_ + 1 == levels_.size()) {
        finish("success");
    } else {
        phase_ = MatchPhase::between;
        deadline_ = now + 8.;
    }
    if (phase_ == MatchPhase::results) {
        for (const auto& [id, stage] : round.players) {
            auto& player = players_.at(id);
            if (player.connected && (stage.life == Life::finished || stage.life == Life::survived)) {
                player.life = stage.life;
            }
        }
    }
}

void Match::finish(std::string_view outcome) noexcept {
    phase_ = MatchPhase::results;
    outcome_ = outcome;
}

void Match::cancel(std::string_view error) {
    if (active()) {
        error_ = error;
        finish("interrupted");
        phase_ = MatchPhase::cancelled;
    }
}

bool Match::advance(double now) {
    if (phase_ != MatchPhase::between) return false;
    if (const auto deadline = match_deadline(); deadline && now >= *deadline) {
        finish_at_limit();
        return false;
    }
    if (now < transition_at_
        || (!series() && !lobby_duration_ && mode_ != Mode::infection && index_ + 1 >= levels_.size())
        || !std::ranges::all_of(players_, [](const auto& entry) {
            return !entry.second.connected || entry.second.presented;
        })) {
        return false;
    }
    ++index_;
    phase_ = MatchPhase::loading;
    return true;
}

Json Match::snapshot() const {
    auto players = Json::object();
    std::optional<SeriesRank> best;
    unsigned leaders = 0;
    if (series() && phase_ == MatchPhase::results) {
        for (const auto& [id, player] : players_) {
            if (!player.connected) continue;
            const auto rank = ranking(player);
            if (!best || rank > *best) {
                best = rank;
                leaders = 1;
            } else if (rank == *best) {
                ++leaders;
            }
        }
    }
    const auto awards = phase_ == MatchPhase::results ? select_awards(best, leaders) : std::map<PlayerId, MatchAward>{};
    for (const auto& [id, player] : players_) {
        auto& entry = players[std::to_string(id)] = {{"nickname", player.nickname},
            {"state", player.life == Life::waiting ? std::string_view("alive") : name(player.life)},
            {"elapsed", player.elapsed}, {"passed", player.passed}, {"points", player.points}};
        if (mode_ == Mode::infection) {
            entry["role"] = player.infected ? "infected" : "runner";
        }
        if (player.life == Life::left) entry["result"] = "defeat";
        if (const auto award = awards.find(id); award != awards.end())
            entry["award"] = match_award_names[static_cast<std::size_t>(award->second)];
        if (series()) {
            entry["failures"] = mode_ == Mode::versus ? player.awards.deaths : player.failures;
            entry["hunts"] = player.pursuer_rounds;
            if (player.connected && best) {
                entry["result"] = ranking(player) != *best ? "placed" : leaders > 1 ? "draw" : "winner";
            }
        }
    }
    const auto route = static_cast<std::size_t>(route_);
    Json result{{"id", id_}, {"mode", name(mode_)}, {"preset", route_id(route_)},
            {"label", legacy_route::labels.at(route)}, {"phase", match_phase_names.at(static_cast<std::size_t>(phase_))},
            {"index", index_}, {"total", levels_.size()}, {"level", levels()[level()]},
            {"hunter", hunter_ ? Json(std::to_string(hunter_)) : Json(nullptr)},
            {"players", std::move(players)}, {"outcome", outcome_}, {"error", error_}};
    if (series()) {
        result["series"] = true;
        if (rotates_pursuer()) {
            result["total"] = std::ranges::count_if(players_, [](const auto& entry) {
                return entry.second.connected || entry.second.pursuer_rounds;
            });
        }
        if (phase_ == MatchPhase::between) result["next_level"] = levels()[levels_[(index_ + 1) % levels_.size()]];
    }
    if (mode_ == Mode::infection) result["remaining"] = infection_time_remaining_;
    if (const auto deadline = match_deadline()) result["ends_at"] = *deadline;
    return result;
}

Json Match::transfer() const {
    auto players = Json::object();
    for (const auto& [id, player] : players_) {
        const auto status = player.loaded ? "loaded" : !player.connected || !player.error.empty() ? "failed" : "loading";
        players[std::to_string(id)] = {{"state", status}, {"error", player.error}};
    }
    const auto status = phase_ == MatchPhase::cancelled ? "failed"
        : loaded() || phase_ != MatchPhase::loading ? "ready" : "loading";
    return {{"sequence", sequence_}, {"phase", status}, {"level", levels()[level()]},
            {"players", std::move(players)}, {"error", error_}};
}

}