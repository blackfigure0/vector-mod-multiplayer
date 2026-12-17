#include "game_round.hpp"

#include "gameplay/levels.hpp"

#include <algorithm>
#include <cmath>

namespace multiplayer {
namespace {

const Json null;
const Json& field(const Json& value, std::string_view key) {
    if (value.is_object()) {
        const auto item = value.find(key);
        if (item != value.end()) return *item;
    }
    return null;
}

std::string_view text(const Json& value) noexcept {
    return value.is_string() ? std::string_view(value.get_ref<const std::string&>()) : std::string_view{};
}

constexpr uint32_t locked = VMOD_SCENE_LOCK_RESTART;
constexpr uint32_t held = VMOD_SCENE_LOCK_RESTART | VMOD_SCENE_HOLD;
constexpr double release_report_retry_seconds = .1;

enum class CompetitiveMembership { none, unlisted, connected };

CompetitiveMembership competitive_membership(const RoundSnapshot& state, PlayerId player) noexcept {
    if (!player) return CompetitiveMembership::none;
    if (state.match) {
        if (state.match->mode == Mode::free_roam || state.match->phase == MatchPhase::cancelled)
            return CompetitiveMembership::none;
        const auto* member = state.match->participant(player);
        if (!member) return CompetitiveMembership::unlisted;
        return member->connected ? CompetitiveMembership::connected : CompetitiveMembership::none;
    }
    if (state.mode == Mode::free_roam || (!active(state.phase) && state.phase != Phase::results))
        return CompetitiveMembership::none;
    const auto* member = state.participant(player);
    if (!member) return CompetitiveMembership::unlisted;
    return member->connected ? CompetitiveMembership::connected : CompetitiveMembership::none;
}

}

void GameRound::reset() noexcept {
    clear_infection_speed();
    infected_outfit_generation_ = 0;
    release_match_presentation();
    if (control_flags_) api_.set_scene_control(api_.context, 0, 0);
    control_flags_ = 0;
    prepared_ = released_ = reported_ = presented_ = failed_ = false;
    prepared_generation_ = 0;
    external_requested_generation_ = 0;
    catch_retry_until_.reset();
    catch_presentation_failed_ = false;
    restart_ = 0;
    round_ = load_sequence_ = 0;
    present_at_ = 0;
    return_to_menu_at_.reset();
    return_to_menu_ = 0;
    return_failed_ = returned_to_menu_ = false;
    hunter_ = infection_ = false;
    loading_.reset();
    events_.clear();
}

void GameRound::release_match_presentation() noexcept {
    set_hunter_indicator_hidden(false);
    const bool trick_release_failed = !set_trick_access(false);
    if (trick_release_failed && !trick_release_failed_ && api_.log)
        api_.log(api_.context, vmod::view("Could not release multiplayer trick access; cleanup will retry."));
    trick_release_failed_ = trick_release_failed;
    const bool failed = !suppress_tutorials(false);
    tutorial_policy_ready_ = !failed;
    if (failed && !tutorial_release_failed_ && api_.log) {
        api_.log(api_.context, vmod::view("Could not release competitive tutorial suppression; cleanup will retry."));
    }
    tutorial_release_failed_ = failed;
}

void GameRound::load(const Json& request, double now) {
    const auto sequence = integer(field(request, "sequence"), UINT32_MAX);
    const auto level = level_index(text(field(request, "level")));
    if (!sequence || *sequence <= load_sequence_ || !level) return;
    clear_infection_speed();
    restart_ = 0;
    external_requested_generation_ = 0;
    load_sequence_ = *sequence;
    return_to_menu_at_.reset();
    return_to_menu_ = 0;
    return_failed_ = returned_to_menu_ = false;
    loading_ = Load{*sequence, levels()[*level], now + 18.};
}

void GameRound::tick_load(const vmod_scene_frame& frame, std::string_view level, double now) {
    if (now >= loading_->deadline) {
        report_load("Vector did not confirm the level load.");
        return;
    }
    if (!loading_->token) {
        if (!frame.generation || frame.state == VMOD_SCENE_LOADING || frame.state == VMOD_SCENE_UNKNOWN) return;
        const auto status = api_.request_scene(api_.context, frame.generation, VMOD_SCENE_LOAD,
                                              vmod::view(loading_->level), &loading_->token);
        if (status == VMOD_OK) {
            if (infected_outfit_generation_) {
                if (api_.scene_actor_action(api_.context, frame.generation, VMOD_ACTOR_RESTORE_OUTFIT) != VMOD_OK) {
                    report_load("Vector could not restore the player's outfit.");
                    return;
                }
                infected_outfit_generation_ = 0;
            }
            control_flags_ = 0;
        } else if (status != VMOD_LIMIT && status != VMOD_NOT_FOUND) {
            report_load("Vector declined the level load.");
        }
        return;
    }
    std::uint32_t result{};
    if (api_.poll_scene(api_.context, loading_->token, &result) != VMOD_OK || result > VMOD_SCENE_READY) {
        report_load("Vector could not load the level.");
    } else if (result == VMOD_SCENE_READY && frame.state == VMOD_SCENE_PLAYING
               && level_index(level) == level_index(loading_->level)) {
        report_load("");
    }
}

void GameRound::report_load(std::string_view error) {
    events_.push_back({{"type", "level_loaded"}, {"sequence", loading_->sequence}, {"error", error}});
    loading_.reset();
}

void GameRound::tick(const vmod_scene_frame& frame, std::string_view level, const RoundSnapshot& mode, PlayerId player,
                     double local_now, std::optional<double> server_now) {
    const auto membership = competitive_membership(mode, player);
    set_hunter_indicator_hidden(membership == CompetitiveMembership::connected);
    tutorial_policy_ready_ = suppress_tutorials(membership != CompetitiveMembership::none);
    if (!tutorial_policy_ready_) return;
    if (!loading_) present_catch(frame, level, mode, player, local_now);
    if (tick_match_results(frame, mode, player, local_now)) return;
    if (loading_) {
        tick_load(frame, level, local_now);
        return;
    }
    const auto phase = mode.phase;
    hunter_ = mode.hunter.has_value();
    infection_ = mode.infection.has_value();
    hunter_role_ = hunter_ && mode.hunter->hunter == player;
    const auto round = mode.round;
    const auto* member = mode.participant(player);
    if (round != round_) {
        clear_infection_speed();
        infected_outfit_generation_ = 0;
        control(frame, 0);
        round_ = round;
        restart_ = 0;
        prepared_ = released_ = reported_ = presented_ = failed_ = false;
        prepared_generation_ = 0;
        external_requested_generation_ = 0;
        catch_retry_until_.reset();
        catch_presentation_failed_ = false;
        present_at_ = 0.;
    }
    if (!round || !player || phase == Phase::idle || phase == Phase::cancelled || !member) {
        clear_infection_speed();
        infected_outfit_generation_ = 0;
        control(frame, 0);
        return;
    }
    const bool presenting = phase == Phase::stopping || phase == Phase::results;
    if (presenting) clear_infection_speed();
    if (failed_) return;
    const bool same_level = mode.level == level;
    if (!presenting) {
        if (!server_now || !same_level || member->life == Life::caught) return;
        tick_round(frame, *member, local_now, *server_now);
    }
    const bool infected = infection_ && member->infected();
    if (infected && vmod::supports(&api_, VMOD_CAP_INFECTED_OUTFIT)
        && same_level && prepared_ && !failed_ && frame.state == VMOD_SCENE_PLAYING
        && infected_outfit_generation_ != frame.generation) {
        const auto status = api_.scene_actor_action(api_.context, frame.generation, VMOD_ACTOR_INFECTED_OUTFIT);
        if (status == VMOD_LIMIT || status == VMOD_NOT_FOUND) return;
        if (status != VMOD_OK) {
            fail();
            return;
        }
        infected_outfit_generation_ = frame.generation;
    }
    if (presenting) {
        if (!failed_) tick_presentation(frame, mode, local_now);
        return;
    }
    if (!infection_ || failed_ || external_required_) return;
    if (phase == Phase::running && running() && member->life == Life::running) {
        if (frame.state == VMOD_SCENE_PLAYING) {
            update_infection_speed(frame, static_cast<float>(member->run_bonus.value_or(infected ? mode.infection->speed_bonus : 0.)));
        }
    } else {
        clear_infection_speed();
    }
}

void GameRound::present_catch(const vmod_scene_frame& frame, std::string_view level, const RoundSnapshot& mode,
                              PlayerId player, double now) {
    if (!mode.hunter || !prepared_ || failed_ || reported_ || catch_presentation_failed_
        || mode.round != round_ || mode.level != level || frame.generation != prepared_generation_
        || (frame.state != VMOD_SCENE_PLAYING && frame.state != VMOD_SCENE_PAUSED
            && !(mode.simulation_required && frame.state == VMOD_SCENE_DEAD))) return;
    const auto* member = mode.participant(player);
    if (!member || member->life != Life::caught || !member->catch_command || !mode.session) return;
    if (mode.simulation_required) {
        if (frame.state != VMOD_SCENE_DEAD) return;
        events_.push_back({{"type", "hunter_ack"}, {"session", *mode.session}, {"round", round_}, {"command", *member->catch_command}});
        present_at_ = now + .85; reported_ = true;
        return;
    }

    constexpr double retry_seconds = 2.;
    if (!catch_retry_until_) catch_retry_until_ = now + retry_seconds;
    const auto status = now < *catch_retry_until_
        ? api_.scene_actor_action(api_.context, frame.generation, VMOD_ACTOR_CAUGHT) : VMOD_NOT_FOUND;
    if (status == VMOD_OK) {
        events_.push_back({{"type", "hunter_ack"}, {"session", *mode.session},
                           {"round", round_}, {"command", *member->catch_command}});
        present_at_ = now + .85;
        reported_ = true;
    } else if ((status != VMOD_NOT_FOUND && status != VMOD_LIMIT) || now >= *catch_retry_until_) {
        catch_presentation_failed_ = true;
        if (api_.log) api_.log(api_.context, vmod::view("Could not present the authoritative Hunter catch."));
    }
}

void GameRound::tick_round(const vmod_scene_frame& frame, const RoundPlayer& member, double local_now, double server_now) {
    if (!prepared_) {
        if (!restart_) {
            if (frame.state != VMOD_SCENE_PLAYING && frame.state != VMOD_SCENE_DEAD && frame.state != VMOD_SCENE_FINISHED) return;
            if (!control(frame, held)) {
                fail();
                return;
            }
            const auto status = api_.request_scene(api_.context, frame.generation, VMOD_SCENE_RESTART, {}, &restart_);
            if (status != VMOD_OK && status != VMOD_LIMIT) fail();
            return;
        }
        std::uint32_t result{};
        if (api_.poll_scene(api_.context, restart_, &result) != VMOD_OK || result > VMOD_SCENE_READY) {
            fail();
        } else if (result == VMOD_SCENE_READY && frame.state == VMOD_SCENE_PLAYING) {
            if ((hunter_ || infection_) && !external_required_
                && api_.scene_actor_action(api_.context, frame.generation, VMOD_ACTOR_BOT_DISABLE) != VMOD_OK) {
                fail();
                return;
            }
            if (infection_ && vmod::supports(&api_, VMOD_CAP_INFECTED_MODEL_PREPARE)) {
                const auto readiness = api_.scene_actor_action(api_.context, frame.generation, VMOD_ACTOR_PREPARE_INFECTED_MODELS);
                if (readiness == VMOD_LIMIT || readiness == VMOD_NOT_FOUND) return;
                if (readiness != VMOD_OK) {
                    fail();
                    return;
                }
            }
            const auto outfit = hunter_role_ ? VMOD_ACTOR_HUNTER_OUTFIT
                : member.infected() && vmod::supports(&api_, VMOD_CAP_INFECTED_OUTFIT) ? VMOD_ACTOR_INFECTED_OUTFIT
                : VMOD_ACTOR_RESTORE_OUTFIT;
            const bool checks_outfit = vmod::supports(&api_, VMOD_CAP_ROUND_OUTFIT_READY);
            if (checks_outfit || outfit == VMOD_ACTOR_HUNTER_OUTFIT) {
                const auto status = api_.scene_actor_action(api_.context, frame.generation, outfit);
                if (status == VMOD_LIMIT || status == VMOD_NOT_FOUND) return;
                if (status != VMOD_OK) { fail(); return; }
            }
            if (checks_outfit) {
                const auto readiness = api_.scene_actor_action(api_.context, frame.generation, VMOD_ACTOR_ROUND_OUTFIT_READY);
                if (readiness == VMOD_LIMIT || readiness == VMOD_NOT_FOUND) return;
                if (readiness != VMOD_OK) {
                    fail();
                    return;
                }
                if (outfit == VMOD_ACTOR_INFECTED_OUTFIT) infected_outfit_generation_ = frame.generation;
            }
            if (external_required_) {
                external_requested_generation_ = frame.generation;
                if (external_ready_generation_ != frame.generation) return;
            }
            prepared_ = true;
            prepared_generation_ = frame.generation;
            event("prepared");
        }
        return;
    }
    if (!released_) {
        const auto release = member.release_at;
        if (release && server_now >= *release && member.prepared) {
            if (!control(frame, locked)) {
                fail();
                return;
            }
            released_ = true;
            event("released");
            next_release_report_at_ = local_now + release_report_retry_seconds;
        }
        return;
    }

    if (infection_ && member.life == Life::waiting) {
        if (local_now >= next_release_report_at_) {
            event("released");
            next_release_report_at_ = local_now + release_report_retry_seconds;
        }
        return;
    }

    if (!reported_ && (frame.state == VMOD_SCENE_DEAD || frame.state == VMOD_SCENE_FINISHED)) {
        const bool dead = frame.state == VMOD_SCENE_DEAD;
        const auto release = member.release_at;
        if (!release || server_now < *release) return;
        event(dead ? "dead" : "finished", server_now - *release, server_now);
        reported_ = true;
        present_at_ = local_now + (dead ? .85 : 1.1);
    }
    if (reported_ && local_now >= present_at_) control(frame, held);
}

void GameRound::update_infection_speed(const vmod_scene_frame& frame, float bonus) {
    const auto target = 1.f + std::clamp(bonus, -.1f, .2f);
    if (target != speed_target_ || frame.elapsed_ticks < speed_transition_tick_) {
        speed_from_ = target < 1.f || target >= 1.2f || speed_target_ >= 1.2f || speed_target_ < 1.f ? target : speed_applied_;
        speed_target_ = target;
        speed_transition_tick_ = frame.elapsed_ticks;
    }
    const auto fraction = std::min(static_cast<float>(frame.elapsed_ticks - speed_transition_tick_) / 36.f, 1.f);
    const auto next = std::lerp(speed_from_, speed_target_, fraction * fraction * (3.f - 2.f * fraction));
    if (next == speed_applied_) return;
    if (!vmod::supports(&api_, VMOD_CAP_LOCAL_RUN_SPEED) || !api_.set_local_run_speed) {
        fail();
        return;
    }
    const auto status = api_.set_local_run_speed(api_.context, frame.generation, next);
    if (status == VMOD_NOT_FOUND) return;
    if (status != VMOD_OK) {
        fail();
        return;
    }
    speed_applied_ = next;
}

void GameRound::clear_infection_speed() noexcept {
    if (speed_applied_ != 1.f && api_.set_local_run_speed(api_.context, 0, 1.f) != VMOD_OK) return;
    speed_from_ = speed_target_ = speed_applied_ = 1.f;
    speed_transition_tick_ = 0;
}

void GameRound::tick_presentation(const vmod_scene_frame& frame, const RoundSnapshot& mode, double now) {
    const bool next_infection_map = mode.infection && mode.match && mode.match->phase == MatchPhase::between;
    if (next_infection_map) present_at_ = now;
    else if (!present_at_) present_at_ = now + 1.1;
    if (now < present_at_) return;
    const bool held_for_presentation = control(frame, held);
    if (!presented_ && mode.match && mode.match->phase == MatchPhase::between) {
        if (held_for_presentation) {
            presented_ = true;
            event("presented");
        } else {
            fail();
        }
    }
}

bool GameRound::tick_match_results(const vmod_scene_frame& frame, const RoundSnapshot& mode, PlayerId player, double now) {
    const bool final = mode.match && (mode.match->phase == MatchPhase::results || mode.match->phase == MatchPhase::cancelled)
        && mode.match->participant(player);
    if (!final) {
        return_to_menu_at_.reset();
        return_to_menu_ = 0;
        return_failed_ = returned_to_menu_ = false;
        return false;
    }
    loading_.reset();
    clear_infection_speed();
    released_ = false;
    if (!return_to_menu_at_) return_to_menu_at_ = now + 1.25;
    if (frame.state == VMOD_SCENE_MENU) {
        returned_to_menu_ = control(frame, 0);
        return true;
    }
    if (returned_to_menu_) {
        return true;
    }
    if (frame.state != VMOD_SCENE_PLAYING && frame.state != VMOD_SCENE_PAUSED
        && frame.state != VMOD_SCENE_DEAD && frame.state != VMOD_SCENE_FINISHED)
        return true;
    if (return_to_menu_) {
        std::uint32_t result{};
        if (api_.poll_scene(api_.context, return_to_menu_, &result) == VMOD_OK && result <= VMOD_SCENE_READY)
            return true;
        return_to_menu_ = 0;
        return_to_menu_at_ = now + .5;
    }
    if (now < *return_to_menu_at_) {
        tick_presentation(frame, mode, now);
        return true;
    }
    if ((reported_ && now < present_at_)
        || (catch_retry_until_ && !reported_ && !catch_presentation_failed_ && now < *catch_retry_until_)) return true;
    const auto status = api_.request_scene(api_.context, frame.generation, VMOD_SCENE_RETURN, {}, &return_to_menu_);
    if (status != VMOD_OK) {
        return_to_menu_ = 0;
        return_to_menu_at_ = now + .5;
        if (!return_failed_ && api_.log)
            api_.log(api_.context, vmod::view("Could not return from match results. Retrying the native menu request."));
        return_failed_ = true;
    }
    return true;
}

void GameRound::event(std::string_view kind, std::optional<double> elapsed, std::optional<double> stamp) {
    Json result{{"type", "one_life_event"}, {"round", round_}, {"kind", kind}};
    if (elapsed) result["elapsed"] = *elapsed;
    if (stamp) result["occurred_at"] = *stamp;
    events_.push_back(std::move(result));
}

void GameRound::fail() {
    if (!failed_) event("failed");
    clear_infection_speed();
    if (control_flags_) api_.set_scene_control(api_.context, 0, 0);
    control_flags_ = 0;
    failed_ = true;
}

bool GameRound::control(const vmod_scene_frame& frame, uint32_t flags) noexcept {
    if (!flags && !control_flags_) return true;
    const auto status = api_.set_scene_control(api_.context, frame.generation, flags);
    if (status != VMOD_OK) return false;
    control_flags_ = flags;
    return true;
}

bool GameRound::set_trick_access(bool enabled) noexcept {
    if (tricks_available_ == enabled) return true;
    if (!vmod::supports(&api_, VMOD_CAP_TRICK_ACCESS) || !api_.set_trick_access
        || api_.set_trick_access(api_.context, enabled ? 1 : 0) != VMOD_OK) return false;
    tricks_available_ = enabled;
    return true;
}

bool GameRound::suppress_tutorials(bool enabled) noexcept {
    if (tutorials_suppressed_ == enabled) return true;
    if (!vmod::supports(&api_, VMOD_CAP_TUTORIAL_SUPPRESSION) || !api_.set_tutorial_suppression
        || api_.set_tutorial_suppression(api_.context, enabled ? 1 : 0) != VMOD_OK) return false;
    tutorials_suppressed_ = enabled;
    return true;
}

void GameRound::set_hunter_indicator_hidden(bool hidden) noexcept {
    if (!apply_indicator_visibility_) return;
    if (hunter_indicator_hidden_ == hidden) {
        hunter_indicator_request_failed_ = false;
        return;
    }
    if (apply_indicator_visibility_(api_.context, hidden ? 1 : 0) == VMOD_OK) {
        hunter_indicator_hidden_ = hidden;
        hunter_indicator_request_failed_ = false;
    } else {
        if (!hunter_indicator_request_failed_ && api_.log) {
            api_.log(api_.context, vmod::view("Could not change the native Hunter indicator visibility."));
        }
        hunter_indicator_request_failed_ = true;
    }
}

}