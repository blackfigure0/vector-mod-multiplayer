#include "round_snapshot.hpp"
#include "route_wire.hpp"

#include <algorithm>
#include <charconv>
#include <cmath>

namespace multiplayer {
namespace {

const Json& field(const Json& value, std::string_view key) {
    static const Json missing;
    const auto found = value.find(key);
    return found != value.end() ? *found : missing;
}

std::string_view text(const Json& value) {
    return value.is_string() ? std::string_view(value.get_ref<const std::string&>()) : std::string_view{};
}

PlayerId player_id(std::string_view value) {
    if (value.empty() || (value.size() > 1 && value.front() == '0')) return 0;
    PlayerId id{};
    const auto parsed = std::from_chars(value.data(), value.data() + value.size(), id);
    return parsed.ec == std::errc{} && parsed.ptr == value.data() + value.size() ? id : 0;
}

PlayerId hunter_id(const Json& value) {
    return value.is_string() ? player_id(text(value)) : static_cast<PlayerId>(integer(value, UINT16_MAX).value_or(0));
}

std::optional<Phase> round_phase(std::string_view value) {
    for (auto phase : {Phase::idle, Phase::preparing, Phase::countdown, Phase::running,
                       Phase::stopping, Phase::results, Phase::cancelled}) {
        if (name(phase) == value) return phase;
    }
    return {};
}

std::optional<Life> player_life(std::string_view value) {
    for (auto life : {Life::waiting, Life::running, Life::dead, Life::finished, Life::left, Life::caught, Life::survived}) {
        if (name(life) == value) return life;
    }
    return {};
}

Outcome round_outcome(std::string_view value) {
    for (auto outcome : {Outcome::defeat, Outcome::success, Outcome::interrupted, Outcome::hunter_dead,
                         Outcome::hunter_finished, Outcome::runners_done, Outcome::infected_win,
                         Outcome::survivors_win, Outcome::hunter_left}) {
        if (name(outcome) == value) return outcome;
    }
    return Outcome::pending;
}

std::optional<RoundRole> round_role(std::string_view value) {
    if (value == "runner") return RoundRole::runner;
    if (value == "hunter") return RoundRole::hunter;
    if (value == "infected") return RoundRole::infected;
    return {};
}

HunterAbility hunter_ability(const Json& value) {
    if (value == "") return HunterAbility::none;
    if (value == "shoot") return HunterAbility::shoot;
    return HunterAbility::unknown;
}

HunterAbilities decode_hunter_abilities(const Json& value) {
    HunterAbilities abilities;
    abilities.kind = hunter_ability(field(value, "kind"));
    abilities.serial = integer(field(value, "serial"), UINT32_MAX).value_or(0);
    abilities.fired = field(value, "fired") == true;
    abilities.shot_ready_at = number(field(value, "shot_ready_at")).value_or(0.);
    abilities.shot_cooldown = number(field(value, "shot_cooldown")).value_or(3.);

    const auto& hits = field(value, "hits");
    const auto& times = field(value, "hit_times");
    if (hits.is_object() && hits.size() <= max_players) {
        for (const auto& [key, hit] : hits.items()) {
            const auto id = player_id(key);
            const auto serial = integer(hit, UINT32_MAX);
            if (id && serial && *serial) abilities.hits.emplace(id, HunterHit{*serial, number(field(times, key))});
        }
    }
    const auto& shots = field(value, "shots");
    if (shots.is_array() && shots.size() <= hunter_projectile_limit) {
        for (const auto& shot : shots) {
            const auto& origin = field(shot, "origin");
            if (!origin.is_array() || origin.size() != 2) continue;
            const auto x = number(origin[0]);
            const auto y = number(origin[1]);
            const auto stamp = number(field(shot, "stamp"));
            const auto end = number(field(shot, "end"));
            const auto direction = number(field(shot, "direction"));
            if (x && y && stamp && end && direction && std::abs(*direction) == 1)
                abilities.shots.push_back({{*x, *y}, *stamp, *end, static_cast<int>(*direction)});
        }
    }
    return abilities;
}

HunterSnapshot decode_hunter(const Json& value) {
    HunterSnapshot hunter;
    hunter.hunter = hunter_id(field(value, "hunter"));
    hunter.catch_radius = number(field(value, "catch_radius")).value_or(0.);
    hunter.catch_height_factor = number(field(value, "catch_height_factor")).value_or(0.);
    hunter.runner_crouch = field(value, "runner_crouch") == true;
    hunter.runner_crouch_grounded = field(value, "runner_crouch_grounded") == true;
    hunter.runner_crouch_full = field(value, "runner_crouch_full") == true;
    const auto& charge = field(value, "hand_charge");
    const auto target = integer(field(charge, "target"), UINT16_MAX);
    const auto serial = integer(field(charge, "serial"), UINT32_MAX);
    const auto start = number(field(charge, "started_at"));
    if (charge.is_object() && target && serial && start)
        hunter.hand_charge = HunterHandCharge{static_cast<PlayerId>(*target), *serial, *start, field(charge, "shooting") == true};
    const auto& abilities = field(value, "abilities");
    if (abilities.is_object()) hunter.abilities = decode_hunter_abilities(abilities);
    return hunter;
}

}

const RoundPlayer* RoundSnapshot::participant(PlayerId id) const noexcept {
    const auto player = players.find(id);
    return player != players.end() ? &player->second : nullptr;
}

const MatchPlayerSnapshot* MatchSnapshot::participant(PlayerId player_id) const noexcept {
    const auto player = players.find(player_id);
    return player != players.end() ? &player->second : nullptr;
}

const HunterHit* HunterAbilities::hit(PlayerId id) const noexcept {
    const auto found = hits.find(id);
    return found != hits.end() ? &found->second : nullptr;
}

std::optional<MatchSnapshot> decode_match_snapshot(const Json& value, Mode fallback) {
    if (!value.is_object()) return {};
    const auto phase = std::ranges::find(match_phase_names, text(field(value, "phase")));
    if (phase == match_phase_names.end()) return {};
    const auto& mode = field(value, "mode");
    const auto selected = mode.is_null() ? std::optional(fallback) : mode_from_name(text(mode));
    if (!selected) return {};

    MatchSnapshot match;
    match.id = text(field(value, "id"));
    match.mode = *selected;
    match.phase = static_cast<MatchPhase>(phase - match_phase_names.begin());
    match.index = integer(field(value, "index"), UINT32_MAX - 2).value_or(0);
    match.total = integer(field(value, "total"), UINT32_MAX).value_or(0);
    match.hunter = hunter_id(field(value, "hunter"));
    match.series = field(value, "series") == true;
    match.return_to_lobby = field(value, "return_to_lobby") == true;
    match.ends_at = number(field(value, "ends_at"));
    match.remaining = number(field(value, "remaining"));
    match.outcome = text(field(value, "outcome"));
    if (const auto preset = value.find("preset"); preset != value.end()) {
        const auto route = route_from_id(text(*preset));
        if (!route) return {};
        match.route = *route;
    } else {
        match.route = legacy_route::from_label(text(field(value, "label")));
    }

    const auto& players = field(value, "players");
    if (players.is_null()) return match;
    if (!players.is_object() || players.size() > max_players) return {};
    for (const auto& [key, player] : players.items()) {
        const auto id = player_id(key);
        if (!id || !player.is_object()) return {};
        auto& member = match.players[id];
        member.nickname = text(field(player, "nickname"));
        const auto life = text(field(player, "state"));
        member.life = life == "alive" ? Life::waiting : player_life(life);
        member.connected = field(player, "connected") != false;
        member.infected = field(player, "role") == "infected";
        member.result = text(field(player, "result"));
        const auto award = std::ranges::find(match_award_names, text(field(player, "award")));
        if (award != match_award_names.end())
            member.award = static_cast<MatchAward>(award - match_award_names.begin());
        member.passed = integer(field(player, "passed"), UINT32_MAX).value_or(0);
        member.points = integer(field(player, "points"), UINT32_MAX).value_or(0);
        member.failures = integer(field(player, "failures"), UINT32_MAX).value_or(0);
        member.elapsed = number(field(player, "elapsed"));
    }
    return match;
}

std::optional<RoundSnapshot> decode_round_snapshot(const Json& value) {
    if (!value.is_object()) return {};
    const auto mode = mode_from_name(text(field(value, "mode")));
    const auto phase = round_phase(text(field(value, "phase")));
    const auto round = integer(field(value, "round"), UINT32_MAX);
    const auto revision = integer(field(value, "revision"), UINT32_MAX);
    const auto& players = field(value, "players");
    if (!mode || !phase || !round || !revision || !players.is_object() || players.size() > max_players) return {};

    RoundSnapshot snapshot;
    snapshot.mode = *mode;
    snapshot.phase = *phase;
    snapshot.round = *round;
    snapshot.revision = *revision;
    const auto& simulation = field(value, "simulation");
    if (!simulation.is_null()) {
        const auto& resources = field(simulation, "resources");
        const auto& required = field(simulation, "required");
        if (!resources.is_string() || resources.get_ref<const std::string&>().size() != 32 || !required.is_boolean() ||
            !std::ranges::all_of(resources.get_ref<const std::string&>(), [](char value) {
                return (value >= '0' && value <= '9') || (value >= 'a' && value <= 'f');
            })) return {};
        snapshot.simulation_resources = resources.get_ref<const std::string&>();
        snapshot.simulation_required = required.get<bool>();
    }
    snapshot.level = text(field(value, "level"));
    snapshot.start_at = number(field(value, "start_at"));
    if (snapshot.level.size() > 160 || (snapshot.start_at && *snapshot.start_at < 0.)
        || (*phase != Phase::idle && (!*round || *mode == Mode::free_roam))
        || (active(*phase) && (snapshot.level.empty() || !snapshot.start_at))) return {};
    snapshot.outcome = round_outcome(text(field(value, "outcome")));
    snapshot.selected_mode = mode_from_name(text(field(value, "selected_mode")));
    const auto& session = field(value, "session");
    if (session.is_string() && text(session).size() <= 64) snapshot.session = text(session);

    for (const auto& [key, player] : players.items()) {
        const auto id = player_id(key);
        if (!id) continue;
        const auto life = player_life(text(field(player, "state")));
        if (!life) return {};
        auto& member = snapshot.players[id];
        member.nickname = text(field(player, "nickname"));
        member.life = *life;
        member.connected = field(player, "connected") != false;
        member.prepared = field(player, "prepared") == true;
        member.release_at = number(field(player, "release_at"));
        member.elapsed = number(field(player, "elapsed"));
        if (*mode == Mode::hunter || *mode == Mode::infection)
            member.role = round_role(text(field(player, "role")));
        if (*mode == Mode::hunter) {
            member.catch_command = integer(field(player, "command"), UINT32_MAX);
            member.caught_at = number(field(player, "caught_at"));
        } else if (*mode == Mode::infection) {
            member.run_bonus = number(field(player, "run_bonus"));
            member.infectious_at = number(field(player, "infectious_at"));
            member.infected_by = player_id(text(field(player, "infected_by")));
        }
    }

    const auto& match = field(value, "match");
    if (!match.is_null()) {
        snapshot.match = decode_match_snapshot(match, snapshot.selected_mode.value_or(snapshot.mode));
        if (!snapshot.match) return {};
    }
    if (*mode == Mode::hunter) snapshot.hunter = decode_hunter(value);
    if (*mode == Mode::infection) {
        snapshot.infection = InfectionSnapshot{number(field(value, "speed_bonus")).value_or(0.),
            number(field(value, "exit_closed_at")), number(field(value, "expires_at"))};
    }
    return snapshot;
}

Json round_snapshot(const RoundState& state, std::string_view session) {
    auto players = Json::object();
    auto casualties = Json::array();
    for (const auto& [id, participant] : state.players) {
        const auto key = std::to_string(id);
        Json value{{"nickname", participant.nickname}, {"state", name(participant.life)},
                   {"prepared", participant.prepared},
                   {"release_at", state.phase == Phase::preparing ? Json(nullptr) : Json(participant.release_at)},
                   {"elapsed", participant.elapsed ? Json(*participant.elapsed) : Json(nullptr)}};
        if (state.mode == Mode::hunter) {
            value["role"] = id == state.hunter ? "hunter" : "runner";
            value["command"] = participant.life == Life::caught ? id : 0;
            value["caught_at"] = participant.caught_at ? Json(*participant.caught_at) : Json(nullptr);
        }
        if (state.mode == Mode::infection) {
            value["run_bonus"] = infection_run_bonus(state, participant);
            value["role"] = participant.infectious_at ? "infected" : "runner";
            value["infectious_at"] = participant.infectious_at ? Json(*participant.infectious_at) : Json(nullptr);
            if (participant.infected_by) value["infected_by"] = std::to_string(participant.infected_by);
        }
        if (participant.life == Life::dead) {
            casualties.push_back(key);
        }
        players[key] = std::move(value);
    }
    Json result{{"mode", name(state.mode)}, {"round", state.round}, {"revision", state.revision},
                {"phase", name(state.phase)}, {"level", state.level.empty() ? Json(nullptr) : Json(state.level)},
                {"start_at", state.start_at}, {"players", std::move(players)}, {"error", state.error},
                {"selected_mode", name(state.mode)}};
    if (state.mode == Mode::team) {
        result["casualties"] = std::move(casualties);
        result["outcome"] = name(state.outcome);
    }
    if (state.mode == Mode::infection) {
        result["session"] = session;
        result["outcome"] = name(state.outcome);
        result["speed_bonus"] = infection_speed_bonus(state);
        result["stop_at"] = state.stop_at;
        if (state.expires_at) result["expires_at"] = *state.expires_at;
        if (state.exit_closed_at) result["exit_closed_at"] = *state.exit_closed_at;
    }
    if (state.mode == Mode::hunter) {
        result["session"] = session;
        result["hunter"] = std::to_string(state.hunter);
        result["outcome"] = name(state.outcome);
        result["hunter_delay"] = hunter_delay;
        result["catch_radius"] = 250.;
        result["contact_seconds"] = static_cast<double>(.35f);
        result["catch_height_factor"] = 2.;
        result["catch_frames"] = 20;
        result["stop_at"] = state.stop_at;
    }
    return result;
}

}