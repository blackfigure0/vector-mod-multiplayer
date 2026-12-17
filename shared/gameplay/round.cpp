#include "round.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <random>
#include <tuple>

namespace multiplayer {
namespace {

constexpr double preparation_margin = .5;
constexpr double preparation_timeout = 12.;
constexpr double result_settlement_seconds = .25;
constexpr double release_stagger = .5;
constexpr double release_timeout = 2.;
constexpr double hunt_stop_delay = 1.5;
constexpr std::size_t player_limit = 8;

bool valid_time(double value) noexcept {
    return std::isfinite(value) && value >= 0 && value <= 1e12;
}

bool valid_occurrence(const Participant& member, double now, double stamp, double elapsed) noexcept {
    return member.prepared && member.life == Life::running && std::isfinite(stamp)
        && member.release_at <= stamp && stamp <= now && std::isfinite(elapsed)
        && elapsed >= 0 && elapsed <= stamp - member.release_at + .25;
}

PlayerId select_hunter(const std::map<PlayerId, Participant>& players, PlayerId previous) {
    std::vector<PlayerId> candidates;
    for (const auto& [id, participant] : players) {
        if (id != previous) {
            candidates.push_back(id);
        }
    }
    std::random_device random;
    return candidates[std::uniform_int_distribution<std::size_t>(0, candidates.size() - 1)(random)];
}

}

bool terminal(Life life) noexcept {
    return life != Life::waiting && life != Life::running;
}

bool active(Phase phase) noexcept {
    return phase == Phase::preparing || phase == Phase::countdown || phase == Phase::running || phase == Phase::stopping;
}

float infection_speed_bonus(const RoundState& state) noexcept {
    if (state.mode != Mode::infection) return 0.f;
    if (state.recovery_speed) return state.recovery_speed - 1.f;
    return state.stage_bonus;
}

float infection_run_bonus(const RoundState& state, const Participant& member) noexcept {
    if (state.mode != Mode::infection || state.phase != Phase::running || member.life != Life::running) return 0.f;
    if (!member.infectious_at) return state.recovery_speed ? state.survivor_bonus : 0.f;
    return member.catching_up ? state.maximum_bonus : infection_speed_bonus(state);
}

void Round::advance_infection_ramp(double fraction) {
    if (ramp_limit_ <= 0. || fraction <= 0.) return;
    constexpr double increment = .0025;
    const auto target = std::round(fraction * ramp_limit_ / increment) * increment;
    const auto bonus = static_cast<float>(fraction >= 1. ? ramp_limit_ : std::min(target, ramp_limit_));
    if (bonus <= state_.stage_bonus) return;
    state_.stage_bonus = bonus;
    ++state_.revision;
}

void Round::update_pursuit(const std::map<PlayerId, double>& positions) {
    if (state_.mode != Mode::infection || state_.phase != Phase::running) return;
    std::optional<double> last_runner;
    std::vector<std::pair<double, PlayerId>> infected;
    for (const auto& [id, player] : state_.players) {
        if (player.life != Life::running) continue;
        const auto position = positions.find(id);
        if (position == positions.end() || !std::isfinite(position->second)) {
            last_runner.reset();
            break;
        }
        if (player.infectious_at) infected.emplace_back(position->second, id);
        else if (!last_runner || position->second < *last_runner) last_runner = position->second;
    }
    if (!last_runner) {
        for (auto& [id, player] : state_.players) {
            if (std::exchange(player.catching_up, false)) ++state_.revision;
        }
        return;
    }
    std::ranges::sort(infected, std::greater{});
    if (infection_track_ && !infected.empty()) {
        const auto [start, finish] = *infection_track_;
        advance_infection_ramp((infected.front().first - start) / ((finish - start) * rules_.ramp_progress));
    }
    std::optional<double> ahead;
    for (const auto& [x, id] : infected) {
        auto& player = state_.players.at(id);
        const auto gap = *last_runner - x;
        if (!player.opening_gap && player.release_at > state_.start_at && ramp_limit_ > 0.) {
            player.opening_gap = gap;
        }
        if (player.opening_gap && (gap < rules_.pursuit_distance || gap >= *player.opening_gap + rules_.player_width
                                  || ramp_limit_ == 0.)) {
            player.opening_gap = 0.;
        }
        const bool behind = gap >= rules_.pursuit_distance && player.opening_gap.value_or(0.) <= 0.;
        const bool clear = !ahead || *ahead - x > rules_.pursuit_spacing;
        const bool boost = behind && clear;
        if (player.catching_up != boost) {
            player.catching_up = boost;
            ++state_.revision;
        }
        ahead = x;
    }
}

bool Round::start(Mode mode, std::string_view level, std::span<const Member> members,
                  double now, PlayerId hunter, const RoundStart& plan) {
    const auto* rules = mode_descriptor(mode);
    if (!rules || !rules->minimum_round_players || active(state_.phase) || !valid_time(now) || level.empty() || level.size() > 160
        || state_.round == std::numeric_limits<std::uint32_t>::max()) {
        return false;
    }
    RoundState next;
    next.mode = mode;
    next.maximum_bonus = static_cast<float>(rules_.pursuit_max_speed - 1.);
    next.phase = plan.await_preparation || plan.infection_seconds || plan.releases ? Phase::preparing : Phase::countdown;
    next.round = state_.round + 1;
    next.revision = state_.revision + 1;
    next.level = level;
    for (const auto& member : members) {
        if (member.level != level) {
            continue;
        }
        if (!member.id || !member.one_life || (mode == Mode::hunter && !member.hunter)
            || (mode == Mode::infection && !member.infection) || next.players.size() == player_limit) {
            return false;
        }
        Participant participant;
        participant.nickname = member.nickname;
        if (!next.players.try_emplace(member.id, std::move(participant)).second) {
            return false;
        }
    }
    const auto minimum_players = plan.infected.empty() ? rules->minimum_round_players : 2u;
    if (next.players.size() < minimum_players || (mode == Mode::versus && next.players.size() != 2)) {
        return false;
    }
    if (!plan.infected.empty()) {
        if (mode != Mode::infection || !plan.infection_seconds || plan.infected.size() >= next.players.size()) return false;
        for (const auto id : plan.infected) {
            if (!next.players.contains(id)) return false;
            next.players.at(id).infectious_at = 0.;
        }
    } else if (uses_contact(mode)) {
        if (hunter && !next.players.contains(hunter)) {
            return false;
        }
        next.hunter = hunter ? hunter : select_hunter(next.players, previous_hunter_);
    }
    if (mode == Mode::infection && next.hunter) next.players.at(next.hunter).infectious_at = 0.;
    if (plan.infection_seconds && (mode != Mode::infection || !valid_time(*plan.infection_seconds)
        || *plan.infection_seconds == 0.)) return false;
    ReleaseSchedule releases;
    double stagger = 0;
    for (const auto& [id, participant] : next.players) {
        if (plan.releases && !plan.releases->contains(id)) return false;
        const auto delay = plan.releases ? plan.releases->release_at(id, 0.)
            : uses_contact(mode) ? (id == next.hunter ? (mode == Mode::infection ? infected_delay : hunter_delay) : 0.)
                                 : stagger;
        if (!releases.assign(id, delay)) return false;
        stagger += release_stagger;
    }
    state_ = std::move(next);
    releases_ = std::move(releases);
    stage_results_.clear();
    stage_contacts_.clear();
    infection_seconds_ = plan.infection_seconds;
    infection_track_ = plan.infection_track;
    ramp_limit_ = (plan.infected.empty() ? rules_.first_map_speed : rules_.later_map_speed) - 1.;
    recover_until_ = 0.;
    prepare_by_ = now + preparation_timeout;
    ends_at_ = 0;
    if (state_.phase == Phase::countdown) schedule_releases(now + countdown_seconds);
    if (state_.hunter) {
        previous_hunter_ = state_.hunter;
    }
    return true;
}

void Round::schedule_releases(double start_at) {
    state_.start_at = start_at;
    if (infection_seconds_) state_.expires_at = start_at + *infection_seconds_;
    for (auto& [id, member] : state_.players) {
        member.release_at = releases_.release_at(id, start_at);
        if (member.infectious_at) member.infectious_at = member.release_at;
    }
}

bool Round::event(PlayerId player, std::uint32_t round, Event event, double now,
                  double occurred_at, double elapsed) {
    if (round != state_.round || !active(state_.phase) || !valid_time(now)) {
        return false;
    }
    const auto found = state_.players.find(player);
    if (found == state_.players.end()) {
        return false;
    }
    auto& member = found->second;
    const bool team = state_.mode == Mode::team;
    const bool hunt = state_.mode == Mode::hunter;
    const bool infection = state_.mode == Mode::infection;
    if (terminal(member.life) && !(infection_seconds_ && event == Event::left && member.life != Life::left)) {
        return false;
    }
    if (event == Event::left) {
        stage_results_.erase(player);
        discard_pending_infections(player);
        member.life = Life::left;
        ++state_.revision;
        if (infection && (state_.phase == Phase::countdown || state_.phase == Phase::preparing)) {
            cancel("A participant left.");
        } else if (hunt && player == state_.hunter) {
            stop_chase(Outcome::hunter_left, now);
        } else {
            finish_if_ready(now);
        }
        return true;
    }
    if (event == Event::failed && (state_.phase != Phase::stopping || hunt)) {
        cancel("A participant could not confirm game control.");
        return true;
    }
    if (state_.phase == Phase::stopping) {
        if (!team || now > ends_at_) {
            return false;
        }
        const bool eligible_death = event == Event::dead && occurred_at <= state_.stop_at;
        const bool eligible_release = event == Event::released && member.release_at <= state_.stop_at;
        if (!eligible_death && !eligible_release) {
            return false;
        }
    }
    switch (event) {
    case Event::prepared:
        if ((state_.phase != Phase::countdown && state_.phase != Phase::preparing) || member.prepared
            || (infection && state_.phase == Phase::countdown && now >= state_.start_at - preparation_margin)) {
            return false;
        }
        member.prepared = true;
        break;
    case Event::released:
        if (state_.phase == Phase::preparing || !member.prepared || member.life != Life::waiting || now < member.release_at) {
            return false;
        }
        member.life = Life::running;
        member.last_contact = now;
        break;
    case Event::dead:
    case Event::finished:
        if (!valid_occurrence(member, now, occurred_at, elapsed)) {
            return false;
        }
        if (infection_seconds_) {
            stage_results_.try_emplace(player, StageResult{
                event == Event::dead ? Life::dead : Life::finished, occurred_at});
            return true;
        }
        member.life = event == Event::dead ? Life::dead : Life::finished;
        member.elapsed = elapsed;
        if (event == Event::finished) member.finished_at = occurred_at;
        if (team && event == Event::dead && state_.phase != Phase::stopping) {
            state_.phase = Phase::stopping;
            state_.outcome = Outcome::defeat;
            state_.team_failure = player;
            state_.stop_at = now;
            ends_at_ = now + team_death_window;
        }
        if (hunt && player == state_.hunter) {
            if (event == Event::finished) {
                for (auto& [id, runner] : state_.players) {
                    if (id != player && !terminal(runner.life)) {
                        runner.life = Life::caught;
                        runner.caught_at = now;
                        runner.elapsed = std::max(0., now - runner.release_at);
                    }
                }
            }
            stop_chase(event == Event::dead ? Outcome::hunter_dead : Outcome::hunter_finished, now);
        }
        if (infection && event == Event::finished && !member.infectious_at) {
            stop_chase(Outcome::survivors_win, now);
        }
        break;
    case Event::left:
    case Event::failed:
        return false;
    }
    ++state_.revision;
    finish_if_ready(now);
    return true;
}

bool Round::caught(PlayerId runner, double now) {
    if (state_.mode != Mode::hunter || state_.phase != Phase::running || runner == state_.hunter
        || !valid_time(now) || state_.players.at(state_.hunter).life != Life::running) {
        return false;
    }
    const auto found = state_.players.find(runner);
    if (found == state_.players.end() || found->second.life != Life::running || now < found->second.release_at) {
        return false;
    }
    found->second.life = Life::caught;
    found->second.confirmed_capture = true;
    found->second.caught_at = now;
    found->second.elapsed = now - state_.start_at;
    ++state_.revision;
    finish_if_ready(now);
    return true;
}

bool Round::infect(PlayerId source, PlayerId target, double now) {
    if (state_.mode != Mode::infection || state_.phase != Phase::running || !valid_time(now)) return false;
    if (!can_infect(source, target, now)) return false;
    if (infection_seconds_) {
        if (awaiting_stage_result(source, now) || awaiting_stage_result(target, now)) return false;
        return stage_contacts_.try_emplace(std::pair{source, target}, now).second;
    }
    apply_infection(source, target, now, now);
    return true;
}

bool Round::can_infect(PlayerId source, PlayerId target, double stamp) const {
    const auto infected = state_.players.find(source);
    const auto runner = state_.players.find(target);
    return !state_.recovery_speed && stamp >= state_.contact_resume
        && infected != state_.players.end() && infected->second.life == Life::running
        && infected->second.infectious_at && stamp >= *infected->second.infectious_at
        && runner != state_.players.end() && runner->second.life == Life::running
        && !runner->second.infectious_at && stamp >= runner->second.release_at;
}

void Round::discard_pending_infections(PlayerId player) {
    std::erase_if(stage_contacts_, [player](const auto& entry) {
        return entry.first.first == player || entry.first.second == player;
    });
}

void Round::update_recovery(double now, double gap) {
    if (!state_.recovery_speed || (now < recover_until_ && gap < recovery_gap())) return;
    state_.recovery_speed = 0.f;
    state_.survivor_bonus = 0.f;
    state_.contact_resume = now;
    ++state_.revision;
}

void Round::apply_infection(PlayerId source, PlayerId target, double stamp, double now) {
    stage_contacts_.clear();
    ramp_limit_ = 0.;
    state_.stage_bonus = 0.f;
    state_.recovery_speed = static_cast<float>(rules_.recovery_speed);
    state_.survivor_bonus = static_cast<float>(rules_.survivor_speed - 1.);
    recover_until_ = now + rules_.recovery_seconds;
    auto& runner = state_.players.at(target);
    runner.infectious_at = stamp + infection_incubation;
    runner.infected_by = source;
    runner.confirmed_infection = true;
    ++state_.revision;
    finish_if_ready(stamp);
}

bool Round::awaiting_stage_result(PlayerId player, double now) const {
    const auto pending = stage_results_.find(player);
    return pending != stage_results_.end() && pending->second.stamp <= now;
}

void Round::settle_infection_stage(double now) {
    while (state_.phase == Phase::running && (!stage_results_.empty() || !stage_contacts_.empty())) {
        const auto next = std::ranges::min_element(stage_results_, {}, [&](const auto& entry) {
            const auto& [id, result] = entry;
            const bool safe_finish = result.life == Life::finished && !state_.players.at(id).infectious_at;
            return std::tuple{result.stamp, !safe_finish, id};
        });
        const auto contact = std::ranges::min_element(stage_contacts_, {}, [](const auto& entry) { return entry.second; });
        if (contact != stage_contacts_.end() && (next == stage_results_.end() || contact->second < next->second.stamp)) {
            const auto [players, stamp] = *contact;
            if (now < stamp + result_settlement_seconds) break;
            stage_contacts_.erase(contact);
            if (can_infect(players.first, players.second, stamp)) apply_infection(players.first, players.second, stamp, now);
            continue;
        }
        const auto [id, result] = *next;
        if (now < result.stamp + result_settlement_seconds) break;
        stage_results_.erase(next);
        apply_stage_result(id, result);
        finish_if_ready(result.stamp);
    }
}

void Round::apply_stage_result(PlayerId id, const StageResult& result) {
    auto& player = state_.players.at(id);
    player.life = result.life;
    player.elapsed = result.stamp - player.release_at;
    if (player.life == Life::finished) {
        player.finished_at = result.stamp;
        if (!player.infectious_at && std::ranges::none_of(state_.players, [id](const auto& entry) {
                const auto& other = entry.second;
                return entry.first != id && !other.infectious_at && (!terminal(other.life) || other.life == Life::finished);
            })) state_.outcome = Outcome::survivors_win;
        if (player.infectious_at && (!state_.exit_closed_at || result.stamp < *state_.exit_closed_at)) {
            state_.exit_closed_at = result.stamp;
            for (auto& [other, runner] : state_.players) {
                if (!terminal(runner.life) && !runner.infectious_at) {
                    runner.infectious_at = std::max(result.stamp, runner.release_at) + infection_incubation;
                    runner.infected_by = id;
                }
            }
        }
    } else if (!player.infectious_at) {
        player.infectious_at = result.stamp;
    }
    ++state_.revision;
}

void Round::finish_infection_stage(double cutoff) {
    for (const auto& [id, result] : stage_results_) {
        if (result.stamp <= cutoff) apply_stage_result(id, result);
    }
    stage_results_.clear();
    stage_contacts_.clear();
    stop_unfinished_attempts(cutoff);
    state_.stop_at = cutoff;
    state_.phase = Phase::results;
    ++state_.revision;
}

bool Round::contact(PlayerId player, double stamp, double now) {
    const auto found = state_.players.find(player);
    if (!uses_contact(state_.mode) || state_.phase != Phase::running || found == state_.players.end()
        || found->second.life != Life::running || !valid_time(stamp) || !valid_time(now)
        || stamp < found->second.release_at || stamp < now - 2. || stamp > now + .025) {
        return false;
    }
    found->second.last_contact = std::max(found->second.last_contact, std::min(stamp, now));
    return true;
}

void Round::finish_if_ready(double now) {
    if (state_.phase != Phase::countdown && state_.phase != Phase::running) {
        return;
    }
    if (state_.mode == Mode::infection) {
        if (infection_seconds_) {
            const auto healthy = [](const auto& entry) {
                const auto& player = entry.second;
                return !player.infectious_at && (!terminal(player.life) || player.life == Life::finished);
            };
            if (std::ranges::none_of(state_.players, healthy)) {
                stop_chase(Outcome::infected_win, now);
            } else if (std::ranges::none_of(state_.players, [](const auto& entry) {
                    return !entry.second.infectious_at && !terminal(entry.second.life);
                })) {
                finish_infection_stage(now);
            }
            return;
        }
        const auto healthy = [](const auto& entry) {
            return !entry.second.infectious_at && !terminal(entry.second.life);
        };
        const auto infected = [](const auto& entry) {
            return entry.second.infectious_at && !terminal(entry.second.life);
        };
        if (std::ranges::none_of(state_.players, healthy)) {
            stop_chase(Outcome::infected_win, now);
        } else if (std::ranges::none_of(state_.players, infected)) {
            stop_chase(Outcome::survivors_win, now);
        }
    } else if (state_.mode == Mode::hunter) {
        const auto done = [this](const auto& entry) {
            return entry.first == state_.hunter || terminal(entry.second.life);
        };
        if (std::ranges::all_of(state_.players, done)) {
            stop_chase(Outcome::runners_done, now);
        }
    } else if (std::ranges::all_of(state_.players, [](const auto& entry) { return terminal(entry.second.life); })) {
        state_.phase = Phase::results;
        if (state_.mode == Mode::team) {
            const bool anyone_finished = std::ranges::any_of(state_.players, [](const auto& entry) {
                return entry.second.life == Life::finished;
            });
            state_.outcome = anyone_finished ? Outcome::success : Outcome::defeat;
        }
    }
}

void Round::stop_chase(Outcome outcome, double now) {
    state_.phase = Phase::stopping;
    state_.outcome = outcome;
    state_.stop_at = now;
    ends_at_ = now + hunt_stop_delay;
    stop_unfinished_attempts(now);
    ++state_.revision;
}

void Round::stop_unfinished_attempts(double now) {
    for (auto& [id, member] : state_.players) {
        if (!terminal(member.life)) {
            member.life = Life::survived;
            member.elapsed = std::max(0., now - member.release_at);
        }
    }
}

void Round::cancel(std::string_view reason) {
    if (active(state_.phase) && !(state_.mode == Mode::team && state_.phase == Phase::stopping)) {
        state_.error = reason;
        state_.phase = Phase::cancelled;
        if (state_.mode != Mode::one_life) {
            state_.outcome = Outcome::interrupted;
        }
        ++state_.revision;
    }
}

void Round::clear() noexcept {
    RoundState next;
    next.round = state_.round;
    next.revision = state_.revision + 1;
    state_ = std::move(next);
    infection_seconds_.reset();
    stage_results_.clear();
    stage_contacts_.clear();
    ends_at_ = 0;
}

void Round::tick(double now, std::optional<double> deadline) {
    if (!valid_time(now)) {
        return;
    }
    if (state_.expires_at) deadline = state_.expires_at;
    if (deadline && now >= *deadline + rules_.last_map_seconds && active(state_.phase)) {
        const auto cutoff = *deadline + rules_.last_map_seconds;
        if (infection_seconds_ && state_.phase == Phase::running) {
            settle_infection_stage(cutoff + result_settlement_seconds);
            if (state_.phase == Phase::running) finish_infection_stage(cutoff);
        }
        if (active(state_.phase)) {
            stop_unfinished_attempts(cutoff);
            state_.stop_at = cutoff;
            state_.phase = Phase::results;
            ++state_.revision;
        }
        return;
    }
    if (state_.phase == Phase::stopping) {
        if (now > ends_at_ || (uses_contact(state_.mode) && now == ends_at_)) {
            state_.phase = Phase::results;
            ++state_.revision;
        }
        return;
    }
    if (state_.phase == Phase::preparing) {
        if (std::ranges::all_of(state_.players, [](const auto& entry) {
                return entry.second.prepared || entry.second.life == Life::left;
            })) {
            const bool continuing_infection = infection_seconds_ && !state_.hunter;
            schedule_releases(continuing_infection ? now : now + countdown_seconds);
            state_.phase = continuing_infection ? Phase::running : Phase::countdown;
            ++state_.revision;
        } else if (now >= prepare_by_) {
            cancel("Participants did not confirm preparation.");
        }
        return;
    }
    if (state_.phase == Phase::countdown) {
        const auto ready = [](const auto& entry) { return entry.second.prepared || entry.second.life == Life::left; };
        if (now >= state_.start_at - preparation_margin && !std::ranges::all_of(state_.players, ready)) {
            cancel("Participants did not confirm preparation.");
        } else if (now >= state_.start_at) {
            state_.phase = Phase::running;
            ++state_.revision;
        }
        if (!uses_contact(state_.mode)) {
            return;
        }
    }
    if (state_.phase != Phase::running) {
        return;
    }
    if (state_.mode == Mode::infection) {
        update_recovery(now, 0.);
        if (!infection_track_ && ramp_limit_ > 0.) {
            double first_release = now;
            for (const auto& [id, player] : state_.players) {
                if (player.infectious_at) first_release = std::min(first_release, player.release_at);
            }
            advance_infection_ramp((now - first_release) / rules_.fallback_ramp_seconds);
        }
    }
    if (infection_seconds_) {
        settle_infection_stage(now);
        if (state_.phase != Phase::running) return;
    }
    for (const auto& [id, member] : state_.players) {
        if (member.life == Life::waiting && now > member.release_at + release_timeout) {
            cancel("A participant did not confirm release.");
            return;
        }
        if (uses_contact(state_.mode) && member.life == Life::running
            && !awaiting_stage_result(id, now) && now - member.last_contact > 2.) {
            cancel(state_.mode == Mode::infection ? "Infection contact telemetry timed out."
                                                  : "Hunter contact telemetry timed out.");
            return;
        }
    }
}

std::vector<PlayerId> Round::unresponsive_players(double now) const {
    std::vector<PlayerId> players;
    if (state_.phase != Phase::cancelled) return players;
    for (const auto& [id, member] : state_.players) {
        if ((!member.prepared && now >= (state_.start_at ? state_.start_at - preparation_margin : prepare_by_))
            || (member.release_at && member.life == Life::waiting && now > member.release_at + release_timeout)
            || (uses_contact(state_.mode) && member.life == Life::running && now - member.last_contact > 2.)) {
            players.push_back(id);
        }
    }
    return players;
}

std::string_view name(Phase phase) noexcept {
    switch (phase) {
    case Phase::idle: return "idle";
    case Phase::preparing: return "preparing";
    case Phase::countdown: return "countdown";
    case Phase::running: return "running";
    case Phase::stopping: return "stopping";
    case Phase::results: return "results";
    case Phase::cancelled: return "cancelled";
    }
    return {};
}

std::string_view name(Life life) noexcept {
    switch (life) {
    case Life::waiting: return "waiting";
    case Life::running: return "running";
    case Life::dead: return "dead";
    case Life::finished: return "finished";
    case Life::left: return "left";
    case Life::caught: return "caught";
    case Life::survived: return "survived";
    }
    return {};
}

std::string_view name(Outcome outcome) noexcept {
    switch (outcome) {
    case Outcome::pending: return "";
    case Outcome::defeat: return "defeat";
    case Outcome::success: return "success";
    case Outcome::interrupted: return "interrupted";
    case Outcome::hunter_dead: return "hunter_dead";
    case Outcome::hunter_finished: return "hunter_finished";
    case Outcome::runners_done: return "runners_done";
    case Outcome::infected_win: return "infected_win";
    case Outcome::survivors_win: return "survivors_win";
    case Outcome::hunter_left: return "hunter_left";
    }
    return {};
}

}