#include "room.hpp"

#include "gameplay/levels.hpp"
#ifdef MULTIPLAYER_SIMULATION
#include "simulation/simulation_lifecycle.hpp"
#endif

#include <algorithm>
#include <cmath>
#include <random>
#include <stdexcept>

namespace multiplayer {
namespace {

const Json null;
constexpr double maximum_clock_lead_seconds = .025;

const Json& field(const Json& value, std::string_view key) {
    const auto found = value.find(key);
    return found == value.end() ? null : *found;
}

std::optional<Point> score_point(const Json& value) {
    if (!value.is_array() || value.size() != 2) return {};
    const auto x = number(value[0]);
    const auto y = number(value[1]);
    if (!x || !y) return {};
    return Point{*x, *y};
}

std::optional<ScoreAward> score_award(const Json& value) {
    const auto& kind = field(value, "kind");
    const auto tick = integer(field(value, "tick"), UINT32_MAX);
    const auto position = score_point(field(value, "at"));
    const auto site = score_point(field(value, "site"));
    const auto& item = field(value, "item");
    const auto& animation = field(value, "animation");
    if ((kind != "cube" && kind != "trick") || !tick || !position || !site
        || !item.is_string() || item.get_ref<const std::string&>().size() > 47
        || !animation.is_string() || animation.get_ref<const std::string&>().size() > 95) return {};
    return ScoreAward{kind == "cube" ? ScoreKind::cube : ScoreKind::trick, *tick, *position, *site,
        item.get_ref<const std::string&>(), animation.get_ref<const std::string&>()};
}

std::optional<Event> event_kind(const Json& value) {
    if (value == "prepared") return Event::prepared;
    if (value == "released") return Event::released;
    if (value == "dead") return Event::dead;
    if (value == "finished") return Event::finished;
    if (value == "left") return Event::left;
    if (value == "failed") return Event::failed;
    return {};
}

bool valid_hunter_action(const Json& message) {
    const auto& kind = field(message, "kind");
    if (!number(field(message, "occurred_at"))) return false;
    if (kind == "shoot") return true;
    if (kind != "shot_fire" && kind != "ability_cancel" && kind != "ability_done") return false;
    return integer(field(message, "elapsed"), UINT32_MAX).value_or(0) != 0;
}

std::string session_id() {
    std::random_device random;
    std::uniform_int_distribution<> nibble(0, 15);
    std::string id(32, '0');
    for (auto& c : id) {
        c = "0123456789abcdef"[nibble(random)];
    }
    return id;
}

bool retired_restart(const Json& message) {
    const auto& level = field(message, "level");
    if (!level.is_string() || level.get_ref<const std::string&>().empty()
        || level.get_ref<const std::string&>().size() > 160) {
        return false;
    }
    return field(message, "type") == "death"
        ? integer(field(message, "epoch"), UINT32_MAX).has_value()
        : integer(field(message, "round"), UINT32_MAX).value_or(0) != 0;
}

}

Room::Room(Transport& transport, unsigned capacity)
    : transport_(transport), capacity_(capacity) {
    if (!capacity || capacity > max_players) throw std::invalid_argument("Invalid room capacity");
}

#ifdef MULTIPLAYER_SIMULATION
void Room::set_simulation(std::shared_ptr<const SimulationContent> content) {
    if (!content || !peers_.empty() || match_active()) throw std::logic_error("Configure simulation before admitting room peers");
    simulation_ = std::make_unique<SimulationServer>(transport_, std::move(content));
}

void Room::synchronize_simulation() {
    std::vector<SimulationMember> members;
    for (const auto& [connection, peer] : peers_) members.push_back({connection, peer.id, peer.state.epoch, peer.state.level, peer.state.simulation_scene});
    simulation_->synchronize(members, round_.state());
}
#endif

bool Room::join(Connection connection, PlayerId assigned, unsigned appearance) {
    if (!connection || !assigned || !valid_appearance(appearance) || peers_.contains(connection)
        || std::ranges::any_of(peers_, [assigned](const auto& entry) { return entry.second.id == assigned; })) return false;
    if (peers_.size() >= capacity_) {
        transport_.close(connection, "Room full", DisconnectCode::capacity);
        return false;
    }
    Peer joined;
    joined.id = assigned;
    joined.state.appearance = appearance;
    const auto peer = peers_.emplace(connection, std::move(joined)).first;
    if (!transport_.send(connection, control({{"type", "welcome"}, {"player", assigned}}), true)) {
        peers_.erase(peer);
        transport_.close(connection, "Unable to send welcome", DisconnectCode::delivery);
        return false;
    }
    if (!send_control(connection, control({{"type", "one_life"}, {"state", snapshot()}}))) return false;
    send_population(connection, peer->second);
    if (match_) {
        if (!send_control(connection, control({{"type", "game_control"},
            {"state", {{"load", match_->transfer()}, {"queue", nullptr}, {"error", match_->error()}}}}))) return false;
    }
    for (const auto& [other_connection, other] : peers_) {
        if (other_connection != connection) {
            if (!send_control(connection, control({{"type", "peer"}, {"player", other.id},
                                                {"state", write_state(other.state)}}))) return false;
        }
    }
    return true;
}

bool Room::update_state(Peer& peer, const Json& payload, double now) {
    auto next = read_state(payload);
    if (!next || !valid_transition(peer.state, *next)
        || (next->pause_pose && next->pause_pose->player != peer.id)) {
        return false;
    }
    const auto& round = round_.state();
    const bool leaving_level = next->menu && !peer.state.menu && !peer.state.level.empty();
    const bool changed_level = !round.level.empty() && !next->level.empty() && next->level != round.level
        && peer.state.level == round.level;
    const bool awaiting_level = level_loading() && match_->connected(peer.id) && peer.state.menu;
    if (next->menu && !awaiting_level) peer.automatic_match_eligible = false;
    if (leaving_level || changed_level) {
        peer.automatic_match_eligible = false;
        depart_participant(peer.id, now);
    }
    if (active(round.phase) && round.players.contains(peer.id)) {
        if (!terminal(round.players.at(peer.id).life) && next->appearance != peer.state.appearance) {
            return false;
        }
        if (round.mode == Mode::infection && next->epoch != peer.state.epoch) {
            hunt_.forget_contact(peer.id);
            round_.discard_pending_infections(peer.id);
        }
        const bool same_level = next->level == round.level;
        const bool incompatible_infection = round.mode == Mode::infection && (!same_level || !next->infection);
        if (incompatible_infection || (same_level && (!next->one_life || (round.mode == Mode::hunter && !next->hunter)))) {
            round_.event(peer.id, round.round, Event::failed, now);
            publish_round();
        }
    }
    if (write_state(peer.state) != write_state(*next)) {
        peer.state = std::move(*next);
        announce(peer);
    }
    return true;
}

bool Room::round_event(const Peer& peer, const Json& message, double now) {
    const auto sequence = integer(field(message, "round"), UINT32_MAX);
    const auto event = event_kind(field(message, "kind"));
    if (!sequence || !*sequence) return false;
    const auto& state = round_.state();
#ifdef MULTIPLAYER_SIMULATION
    if (simulation_ && simulation_->supports(state.mode, state.level)) {
        if (event == Event::prepared && !simulation_->ready(peer.id)) return false;
        if (event == Event::dead || event == Event::finished || event == Event::released) return true;
    }
#endif
    const bool infection = state.mode == Mode::infection;
    const bool presenting = match_ && match_->phase() == MatchPhase::between
        && (field(message, "kind") == "presented" || event == Event::failed);
    if (infection) {
        if ((!event && !presenting) || event == Event::left) return false;
        if (*sequence != state.round || (!active(state.phase) && !presenting) || !state.players.contains(peer.id)
            || field(message, "session") != Json(session_) || peer.state.level != state.level
            || integer(field(message, "epoch"), UINT32_MAX) != peer.state.epoch) return true;
    }
    if (match_ && field(message, "kind") == "presented") {
        match_->presented(peer.id, *sequence);
        return true;
    }
    if (match_ && event == Event::failed && match_->phase() == MatchPhase::between
        && *sequence == round_.state().round && match_->connected(peer.id)) {
        match_->cancel("A participant failed to present the result.");
        round_.touch();
        publish_round();
        return true;
    }
    if (!event) {
        const bool hunter_match = state.mode == Mode::hunter || (match_ && match_->mode() == Mode::hunter);
        if (hunter_match && field(message, "kind") == "sprint") return true;
        if (!hunter_match || !valid_hunter_action(message)) return false;
#ifdef MULTIPLAYER_SIMULATION
        if (simulation_ && simulation_->supports(state.mode, state.level)) {
            if (field(message, "kind") != "shoot") return true;
            return *sequence != state.round || simulation_->request_ability(peer.id, message, state);
        }
#endif
        if (*sequence == state.round && hunt_.action(state, peer.id, message, now) && hunt_.take_update()) {
            round_.touch();
            publish_round();
        }
        return true;
    }
    if (*event == Event::left) {
        if (*sequence == round_.state().round && round_.state().players.contains(peer.id)) {
            depart_participant(peer.id, now);
        }
        return true;
    }
    double elapsed = 0, stamp = 0;
    if (*event == Event::dead || *event == Event::finished) {
        const auto duration = number(field(message, "elapsed"));
        const auto occurred = number(field(message, "occurred_at"));
        if (!duration || !occurred) {
            return false;
        }
        elapsed = *duration;
        stamp = *occurred;
        if (*sequence != state.round || state.phase != Phase::running) return true;
        const auto member = state.players.find(peer.id);
        if (member == state.players.end() || member->second.life != Life::running) return true;
        if (integer(field(message, "epoch"), UINT32_MAX) != peer.state.epoch
            || peer.state.level != state.level || stamp < now - 2. || stamp > now + maximum_clock_lead_seconds
            || stamp < member->second.release_at || elapsed < 0.
            || elapsed > stamp - member->second.release_at + .25
            || (uses_contact(state.mode) && now - member->second.last_contact > .5)) return false;
        stamp = std::min(stamp, now);
        elapsed = stamp - member->second.release_at;
    }
    if (round_.event(peer.id, *sequence, *event, now, stamp, elapsed)) {
        publish_round();
    }
    return true;
}

bool Room::receive(Connection connection, std::string_view bytes, double now) {
    if (!connection || !std::isfinite(now) || now < 0) {
        return false;
    }
#ifdef MULTIPLAYER_SIMULATION
    if (simulation_ && bytes.starts_with("VAD1")) return false;
    if (simulation_ && (bytes.starts_with("VAI1") || bytes.starts_with("VAA1") || bytes.starts_with("VAB1") || bytes.starts_with("VAX1") || bytes.starts_with("VAK1"))) {
        synchronize_simulation();
        return simulation_->receive(connection, bytes, round_.state(), now);
    }
#endif
    if (!bytes.starts_with('J')) {
        const auto peer = peers_.find(connection);
        if (peer == peers_.end()) return false;
        if (bytes.starts_with("VHS1")) {
#ifdef MULTIPLAYER_SIMULATION
            if (simulation_ && simulation_->supports(round_.state().mode, round_.state().level)) return true;
#endif
            const auto sample = read_hunter_sample(bytes);
            if (!sample) return false;
            return peer->second.state.level == round_.state().level
                && hunt_.receive(round_, peer->second.id, peer->second.state.epoch, session_, *sample, now);
        }
        return route_pose(peer->second, bytes, now);
    }
    const auto message = read_control(bytes);
    if (!message) {
        return false;
    }
    const auto& type = field(*message, "type");
    const auto peer = peers_.find(connection);
    if (peer == peers_.end()) {
        return false;
    }
#ifdef MULTIPLAYER_SIMULATION
    if (simulation_ && (type == "simulation_begin" || type == "simulation_ready")) {
        synchronize_simulation();
        return simulation_->receive(connection, bytes, round_.state(), now);
    }
#endif
    if (type == "state") {
        return update_state(peer->second, field(*message, "state"), now);
    }
    if (type == "time_ping") {
        const auto& token = field(*message, "token");
        if (!token.is_number_integer()) {
            return false;
        }
        return send_control(connection, control({{"type", "time_pong"}, {"token", token}, {"server_time", now}}));
    }
    if (type == "level_loaded") {
        const auto sequence = integer(field(*message, "sequence"), UINT32_MAX);
        const auto& error = field(*message, "error");
        if (!sequence || !*sequence || !error.is_string() || error.get_ref<const std::string&>().size() > 240) {
            return false;
        }
        if (match_ && match_->acknowledge(peer->second.id, *sequence, error.get_ref<const std::string&>())) {
            round_.touch();
            publish_round();
            publish_transfer();
        }
        return true;
    }
    if (type == "hunter_ack") {
        return field(*message, "session") == Json(session_)
            && integer(field(*message, "round"), UINT32_MAX) == round_.state().round
            && round_.state().players.contains(peer->second.id)
            && round_.state().players.at(peer->second.id).life == Life::caught
            && integer(field(*message, "command"), UINT32_MAX) == peer->second.id;
    }
    if (type == "one_life_event") {
        return round_event(peer->second, *message, now);
    }
    if (type == "series_sample") {
        return score_sample(peer->second, *message, now);
    }
    if (type == "death" || type == "restart_done") {
        return retired_restart(*message);
    }
    return false;
}

bool Room::score_sample(const Peer& peer, const Json& message, double now) {
#ifdef MULTIPLAYER_SIMULATION
    if (simulation_ && simulation_->supports(round_.state().mode, round_.state().level)) return true;
#endif
    const auto stamp = number(field(message, "stamp"));
    const auto tick = integer(field(message, "tick"), UINT32_MAX);
    const auto position = score_point(field(message, "at"));
    const auto& events = field(message, "awards");
    const auto& animation = field(message, "animation");
    if (!stamp || !tick || !position || !events.is_array() || events.size() > max_score_awards
        || !animation.is_string() || animation.get_ref<const std::string&>().size() > 95) return false;
    const auto& round = round_.state();
    const bool settling_team_awards = round.mode == Mode::team && round.phase == Phase::stopping
        && *stamp <= round.stop_at && now <= round.stop_at + team_death_window;
    if (!match_ || match_->phase() != MatchPhase::playing
        || (round.phase != Phase::running && !settling_team_awards)
        || integer(field(message, "round"), UINT32_MAX) != round.round
        || integer(field(message, "epoch"), UINT32_MAX) != peer.state.epoch || peer.state.level != round.level
        || *stamp < now - .75 || *stamp > now + maximum_clock_lead_seconds) return true;
    const auto member = round.players.find(peer.id);
    if (member == round.players.end() || member->second.life != Life::running) return true;
    std::array<ScoreAward, max_score_awards> awards{};
    std::size_t count = 0;
    for (const auto& event : events) {
        const auto award = score_award(event);
        if (!award) return false;
        awards[count++] = *award;
    }
    const auto confirmed = series_scoring_.observe(peer.id, member->second.release_at, *stamp,
        *tick, *position, std::span(awards).first(count), animation.get_ref<const std::string&>());
    if (confirmed.points()) {
        match_->record_score(peer.id, confirmed);
        round_.touch();
    }
    return true;
}

bool Room::route_pose(Peer& sender, std::string_view bytes, double now) {
    const auto& state = round_.state();
#ifdef MULTIPLAYER_SIMULATION
    const auto participant = state.players.find(sender.id);
    const bool independent_native = simulation_ && independent_simulation(state.mode, state.phase,
        participant != state.players.end() && participant->second.life != Life::left);
    if (simulation_ && !independent_native) return true;
#else
    constexpr bool independent_native = false;
#endif
    const auto member = state.players.find(sender.id);
    if ((active(state.phase) || (state.phase == Phase::results && match_ && match_->active()))
        && sender.state.level == state.level && !independent_native) {
        if (member == state.players.end() || member->second.life == Life::left) return true;
        const auto participant = member;
        if (terminal(participant->second.life)) {
            if (!sender.visual_deadline) sender.visual_deadline = now + 2.25;
            if (now > *sender.visual_deadline) return true;
        }
    }
    const auto identity = [&sender](const auto& packet) {
        return packet && packet->player == sender.id;
    };
    std::pair<std::uint32_t, std::uint32_t> sequence;
    if (motion_packet(bytes)) {
        const auto motion = decode_motion(bytes);
        if (!identity(motion)) {
            return false;
        }
        if (motion->epoch != sender.state.epoch) return true;
        if (!matches(*motion, sender.state)) return false;
        sequence = {motion->epoch, motion->sequence};
    } else {
        const auto pose = decode_pose(bytes);
        if (!identity(pose)) {
            return false;
        }
        if (pose->epoch != sender.state.epoch) return true;
        if (!matches(*pose, sender.state)) return false;
        sequence = {pose->epoch, pose->sequence};
    }
    if (sender.last_pose && sequence <= *sender.last_pose) {
        return true;
    }
    sender.last_pose = sequence;
    for (const auto& [connection, other] : peers_) {
        if (other.id != sender.id && other.state.level == sender.state.level) {
#ifdef MULTIPLAYER_SIMULATION
            const auto target = state.players.find(other.id);
            if (simulation_ && !independent_simulation(state.mode, state.phase,
                target != state.players.end() && target->second.life != Life::left)) continue;
#endif
            transport_.send(connection, bytes, false);
        }
    }
    return true;
}

void Room::announce(const Peer& peer) {
    const auto data = control({{"type", "peer"}, {"player", peer.id}, {"state", write_state(peer.state)}});
    for (const auto& [connection, other] : peers_) {
        if (other.id != peer.id) {
            send_control(connection, data);
        }
    }
}

bool Room::send_control(Connection connection, std::string_view bytes) {
    if (transport_.send(connection, bytes, true)) return true;
    transport_.close(connection, "Reliable control delivery failed", DisconnectCode::delivery);
    return false;
}

void Room::disconnected(Connection connection, double now) {
    const auto peer = peers_.find(connection);
    if (peer == peers_.end()) {
        return;
    }
    const auto id = peer->second.id;
    peers_.erase(peer);
    depart_participant(id, now);
    const auto data = control({{"type", "remove"}, {"player", id}});
    for (const auto& [destination, other] : peers_) {
        send_control(destination, data);
    }
}

bool Room::can_abandon_series(PlayerId id, double now) {
    if (!match_ || !match_->active()) return false;
    const auto phase = round_.state().phase;
    if (match_->phase() == MatchPhase::playing &&
        (phase == Phase::results || phase == Phase::cancelled))
        tick_match(now);
    return match_->can_abandon(id);
}

void Room::depart_participant(PlayerId id, double now) {
    if (match_ && !match_->series() && match_->phase() == MatchPhase::playing && round_.state().phase == Phase::results) {
        tick_match(now);
    }
    round_.event(id, round_.state().round, Event::left, now);
    if (match_ && match_->left(id)) {
        round_.touch();
        publish_transfer();
    }
    publish_round();
}

void Room::tick(double now) {
    round_.tick(now, match_ ? match_->match_deadline() : std::nullopt);
#ifdef MULTIPLAYER_SIMULATION
    if (simulation_) {
        synchronize_simulation();
        const auto& state = round_.state();
        if (state.phase == Phase::running) for (const auto& [player, participant] : state.players)
            if (participant.life == Life::waiting && participant.prepared && simulation_->ready(player) && now >= participant.release_at)
                round_.event(player, state.round, Event::released, now);
        simulation_->tick(state, now, [&](const SimulationObservation& observation) {
            auto sample = observation.sample;
            sample.session = session_;
            if (!hunt_.receive(round_, observation.player, sample.epoch, session_, sample, now)) return;
            for (const auto& ability : observation.abilities) {
                const Json request{{"kind", ability.kind}, {"occurred_at", sample.pose.stamp}};
                hunt_.action(round_.state(), observation.player, request, sample.pose.stamp);
            }
        });
        simulation_->take_observations();
        for (const auto& score : simulation_->take_scores()) if (match_ && state.phase == Phase::running) {
            match_->record_score(score.player, score.awards); round_.touch();
        }
        for (const auto& result : simulation_->take_results()) {
            const auto member = round_.state().players.find(result.player);
            if (member != round_.state().players.end()) round_.event(result.player, round_.state().round, result.event, now,
                std::min(now, member->second.release_at + result.elapsed), result.elapsed);
        }
    }
#endif
#ifdef MULTIPLAYER_SIMULATION
    hunt_.tick(round_, now, simulation_ && simulation_->supports(round_.state().mode, round_.state().level));
#else
    hunt_.tick(round_, now);
#endif
#ifdef MULTIPLAYER_SIMULATION
    if (simulation_) {
        for (const auto& impact : hunt_.take_impacts()) simulation_->apply_control(impact.player, {simulation::WorldControlKind::hit});
        simulation_->synchronize_rules(round_.state());
    }
#endif
    if (hunt_.take_update()) round_.touch();
    if (match_ && match_->active()) tick_match(now);
    if (selection_ && (!match_ || !match_->active()) && !active(round_.state().phase)) repeat_match(now);
    publish_round();
    if (!std::isfinite(now) || now < next_population_) {
        return;
    }
    next_population_ = now + 1.;
    std::array<unsigned, level_count> counts{};
    for (const auto& [connection, peer] : peers_) {
        if (const auto index = level_index(peer.state.level)) {
            ++counts[*index];
        }
    }
    auto next = Json::array();
    for (std::size_t i = 0; i < counts.size(); ++i) {
        if (counts[i]) {
            next.push_back(Json::array({i, counts[i]}));
        }
    }
    if (next != population_) {
        population_ = std::move(next);
        ++population_revision_;
    }
    for (auto& [connection, peer] : peers_) {
        send_population(connection, peer);
    }
}

bool Room::start(Mode mode, std::string_view level, double now) {
    if (match_ && match_->active()) return false;
    std::vector<Member> members;
    for (const auto& [connection, peer] : peers_) {
        members.push_back({peer.id, peer.state.name, peer.state.level, peer.state.one_life,
                           peer.state.hunter, peer.state.infection});
    }
    if (mode == Mode::team && std::ranges::count(members, level, &Member::level) < 2) return false;
    if (!start_round(mode, level, members, now)) return false;
    match_.reset();
    publish_round();
    return true;
}

bool Room::start_round(Mode mode, std::string_view level, std::span<const Member> members, double now,
                       PlayerId hunter, const RoundStart& plan) {
#ifdef MULTIPLAYER_SIMULATION
    if (simulation_ && !simulation_->supports(mode, level)) return false;
#endif
    auto session = uses_contact(mode) ? session_id() : std::string{};
    auto effective = plan;
#ifdef MULTIPLAYER_SIMULATION
    if (simulation_) {
        effective.await_preparation = true;
        if (mode == Mode::infection) effective.infection_track = simulation_->infection_track(level);
    }
#endif
    if (!round_.start(mode, level, members, now, hunter, effective)) {
        return false;
    }
    session_ = std::move(session);
    hunt_.reset();
    for (auto& [connection, peer] : peers_) peer.visual_deadline.reset();
    return true;
}

bool Room::start_match(Mode mode, Route route, std::size_t start, double now) {
    return mode != Mode::free_roam && begin_match({mode, route, start}, now, false);
}

bool Room::invite_match(Mode mode, Route route, std::size_t start, double now, MatchFormat format,
                       std::optional<unsigned> lobby_duration) {
    return mode != Mode::free_roam && !match_active()
        && begin_match({mode, route, start, 0, format, lobby_duration}, now, true);
}

bool Room::select_match(Mode mode, Route route, std::size_t start, double now) {
    MatchSelection selected{mode, route, start};
    if (mode == Mode::free_roam || level_loading() || !begin_match(selected, now, true)) return false;
    selection_ = selected;
    repeat_at_.reset();
    previous_results_.reset();
    retries_ = 0;
    return true;
}

void Room::schedule_match(Mode mode, Route route, std::size_t start, unsigned minimum_players) {
    const auto* rules = mode_descriptor(mode);
    if (!rules || !rules->minimum_round_players
        || (rules->single_map && route != Route::single)
        || minimum_players < rules->minimum_players || minimum_players > capacity_
        || ordered_route(start, route).empty()) throw std::invalid_argument("Invalid automatic match configuration");
    selection_ = MatchSelection{mode, route, start, minimum_players};
    repeat_at_.reset();
    previous_results_.reset();
    retries_ = 0;
}

bool Room::level_loading() const noexcept {
    return match_ && match_->phase() == MatchPhase::loading;
}

bool Room::restart_match(double now) {
    return selection_ && select_match(selection_->mode, selection_->route, selection_->level, now);
}

void Room::repeat_match(double now) {
    const auto required = mode_descriptor(selection_->mode)->minimum_players;
    const auto available = static_cast<std::size_t>(std::ranges::count_if(peers_, [&](const auto& entry) {
        return entry.second.automatic_match_eligible
            && supports_mode(entry.second.state, selection_->mode);
    }));
    if (available < std::max(required, selection_->minimum_players)) {
        repeat_at_.reset();
        return;
    }
    if (!match_) {
        begin_match(*selection_, now, false);
        return;
    }
    const bool finished = match_->phase() == MatchPhase::results;
    if (!repeat_at_) {
        repeat_at_ = finished ? now + 1.1 : now + (2u << std::min(retries_, 2u));
        if (finished) retries_ = 0;
    }
    if (now < *repeat_at_) return;
    if (!finished && retries_ >= 3 && !selection_->minimum_players) {
        selection_.reset();
        return;
    }
    if (finished) {
        auto results = snapshot();
        results.erase("previous_results");
        previous_results_ = std::move(results);
    } else {
        previous_results_.reset();
    }
    if (begin_match(*selection_, now, false)) {
        if (!finished) retries_ = std::min(retries_ + 1, 3u);
        repeat_at_.reset();
    } else {
        repeat_at_ = now + 1.;
    }
}

bool Room::begin_match(MatchSelection selected, double now, bool replace) {
    const auto [mode, route, start, minimum_players, format, lobby_duration] = selected;
    if (!replace && (active(round_.state().phase) || (match_ && match_->active()))) {
        return false;
    }
    const auto* rules = mode_descriptor(mode);
    if (mode == Mode::versus && (format != MatchFormat::series || peers_.size() != 2)) return false;
    if (!rules || (rules->single_map && route != Route::single)) return false;
    auto playlist = mode == Mode::infection ? infection_playlist(start, format == MatchFormat::series)
        : format == MatchFormat::series ? matchmaking_playlist(start) : ordered_route(start, route);
    const auto required = std::max(rules->minimum_players, minimum_players);
    if (playlist.empty() || peers_.size() < required || !std::isfinite(now) || now < 0
        || load_sequence_ == UINT32_MAX) return false;
    std::vector<Member> members;
    for (const auto& [connection, peer] : peers_) {
        const bool compatible = supports_mode(peer.state, mode);
        if (!replace && (!peer.automatic_match_eligible || !compatible)) continue;
        if (!peer.state.level_control || !compatible) return false;
        members.push_back({peer.id, peer.state.name, peer.state.level, peer.state.one_life,
                           peer.state.hunter, peer.state.infection});
    }
    if (members.size() < required) return false;
    if (replace) for (auto& [connection, peer] : peers_) peer.automatic_match_eligible = true;
    match_.emplace(mode, route, std::move(playlist), members, session_id(), format, lobby_duration, round_.state().hunter);
    load_stage(now);
    return true;
}

void Room::load_stage(double now) {
    if (load_sequence_ == UINT32_MAX) {
        match_->cancel("Level command sequence exhausted.");
        round_.touch();
        return;
    }
    match_->load(++load_sequence_, now);
    round_.clear();
    session_.clear();
    hunt_.reset();
    publish_round();
    const auto command = control({{"type", "load_level"}, {"sequence", load_sequence_},
                                  {"level", levels()[match_->level()]}, {"match", match_->id()}});
    for (const auto& [connection, peer] : peers_) {
        if (match_->connected(peer.id) && !transport_.send(connection, command, true)) {
            transport_.close(connection, "Unable to deliver level command", DisconnectCode::protocol);
        }
    }
    publish_transfer();
}

void Room::tick_match(double now) {
    const auto& round = round_.state();
    match_->observe_round(round);
    if (match_->phase() == MatchPhase::playing && round.phase == Phase::running) match_->observe_running_round();
    switch (match_->phase()) {
    case MatchPhase::loading:
        if (match_->loaded()) {
            if (match_->mode() == Mode::free_roam) {
                match_->finish_transfer();
                publish_transfer();
                return;
            }
            const auto key = level_key(match_->level());
            std::vector<Member> ready;
            for (const auto& [connection, peer] : peers_) {
                if (!match_->participates(peer.id)) continue;
                if (peer.state.level != key || !peer.state.one_life
                    || (match_->mode() == Mode::hunter && !peer.state.hunter)
                    || !supports_mode(peer.state, match_->mode())) {
                    ready.clear();
                    break;
                }
                ready.push_back({peer.id, peer.state.name, key, peer.state.one_life,
                                 peer.state.hunter, peer.state.infection});
            }
            const auto hunter = match_->next_pursuer();
            if (!ready.empty() && start_round(match_->mode(), key, ready, now, hunter, match_->round_start())) {
                series_scoring_.reset(match_->level());
                auto totals = series_scoring_.totals();
#ifdef MULTIPLAYER_SIMULATION
                if (simulation_) totals = simulation_->score_totals(key);
#endif
                match_->playing(round_.state(), totals);
                return;
            }
        }
        if (now >= match_->deadline()) {
            match_->cancel("Participants did not confirm level loading and game control.");
            round_.touch();
            publish_transfer();
        }
        break;
    case MatchPhase::playing:
        if (round.phase == Phase::results) {
            match_->finish_stage(round, now);
            round_.touch();
        } else if (round.phase == Phase::cancelled) {
            const auto unresponsive = round_.unresponsive_players(now);
            for (auto& [connection, peer] : peers_) {
                if (std::ranges::find(unresponsive, peer.id) != unresponsive.end()) peer.automatic_match_eligible = false;
            }
            match_->cancel(round.error);
            round_.touch();
        }
        break;
    case MatchPhase::between:
        if (match_->advance(now)) {
            load_stage(now);
        } else if (match_->phase() == MatchPhase::results) {
            round_.touch();
        } else if (now >= match_->deadline()) {
            match_->cancel("Participants did not confirm the stage presentation.");
            round_.touch();
        }
        break;
    default: break;
    }
}

void Room::publish_transfer() {
    const auto data = control({{"type", "game_control"},
        {"state", {{"load", match_->transfer()}, {"queue", nullptr}, {"error", match_->error()}}}});
    for (const auto& [connection, peer] : peers_) send_control(connection, data);
}

void Room::send_population(Connection connection, Peer& peer) {
    if (peer.population_sent == population_revision_) {
        return;
    }
    if (transport_.send(connection, control(population_snapshot()), true)) {
        peer.population_sent = population_revision_;
    }
}

Json Room::population_snapshot() const {
    return {{"type", "population"}, {"revision", population_revision_}, {"levels", population_}};
}

void Room::set_hunter_geometry(Json walls, Json immunity) {
    hunt_.set_geometry(std::move(walls), std::move(immunity));
}

Json Room::match_snapshot() const {
    if (!match_ || match_->mode() == Mode::free_roam) return nullptr;
    auto snapshot = match_->snapshot();
    return snapshot;
}

Json Room::snapshot() const {
    auto value = round_snapshot(round_.state(), session_);
#ifdef MULTIPLAYER_SIMULATION
    if (simulation_) value["simulation"] = {{"resources", simulation_->fingerprint()},
        {"required", independent_simulation(round_.state().mode, round_.state().phase)
            || simulation_->supports(round_.state().mode, round_.state().level)}};
#endif
    if (round_.state().mode == Mode::hunter) value.update(hunt_.snapshot());
    if (match_ && match_->mode() != Mode::free_roam) {
        value["match"] = match_snapshot();
        value["selected_mode"] = name(match_->mode());
    }
    if (previous_results_ && (round_.state().phase == Phase::idle || round_.state().phase == Phase::countdown)) {
        value["previous_results"] = *previous_results_;
    }
    return value;
}

Json Room::completed_match() const {
    return match_finished() ? match_->snapshot() : Json{};
}

void Room::publish_round() {
    if (published_round_ == round_.state().revision) {
        return;
    }
    const auto data = control({{"type", "one_life"}, {"state", snapshot()}});
    for (const auto& [connection, peer] : peers_) {
        if (!send_control(connection, data)) {
            transport_.close(connection, "Unable to send round update", DisconnectCode::delivery);
        }
    }
    published_round_ = round_.state().revision;
}

}