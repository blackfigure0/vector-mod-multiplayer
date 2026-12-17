#include "simulation_client.hpp"
#include "replication/runner_crouch.hpp"
#include "simulation/simulation_lifecycle.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace multiplayer {
namespace {

using namespace simulation;

const SkeletonState& controlled(const SimulationReplicas::Entry& entry) {
    const auto& world = entry.prediction->predicted();
    return world.state().actors[world.controlled_actor() - 1].movement.skeleton;
}

}

SimulationClient::SimulationClient(const vmod_api& api, WorkerLink& link, const std::filesystem::path& directory)
    : api_(api), link_(link), loading_(std::async(std::launch::async, [directory] { return SimulationContent::load(directory); })) {}

void SimulationClient::reset() {
    const bool presentation_released = !presentation_ || presentation_->reset() == VMOD_OK;
    if (preparation_held_ && api_.set_scene_control(api_.context, 0, 0) == VMOD_OK) preparation_held_ = false;
    if (!presentation_released) throw std::runtime_error("Vector could not release simulated presentation");
    if (preparation_held_) throw std::runtime_error("Vector could not release authoritative preparation control");
    if (replicas_) replicas_->context(0, 0);
    timing_.clear(); inbox_.clear(); round_ = {}; player_ = 0;
    clock_offset_.reset(); rtt_samples_.clear(); rtt_ = 0;
    requested_generation_ = ready_generation_ = 0; epoch_ = held_actions_ = 0;
    mesh_revision_ = body_ = layers_ = 0;
    native_paused_ = false;
    native_result_ = result_started_ = false;
    next_begin_ = deadline_ = 0; input_.reset();
}

void SimulationClient::context(const RoundSnapshot& round, PlayerId player) {
    std::vector<PlayerId> preserve;
    if (replicas_ && player_ == player && round.simulation_required) for (const auto& [generation, entry] : replicas_->entries()) {
        const auto* member = round.participant(entry.player);
        if (entry.free_roam && independent_simulation(round.mode, round.phase, member && member->connected)) preserve.push_back(entry.player);
    }
    const bool keep_own = std::ranges::find(preserve, player) != preserve.end();
    if ((round_.round != round.round && !keep_own) || player_ != player
        || (authoritative_simulation(round_, player_) && !authoritative_simulation(round, player))) reset();
    round_ = round; player_ = player;
    if (replicas_) replicas_->context(round_.round, player_, preserve);
}

void SimulationClient::poll_content() {
    if (loading_.valid() && loading_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        content_ = loading_.get();
        replicas_ = std::make_unique<SimulationReplicas>(content_, [this](std::string bytes, bool) { return link_.send(std::move(bytes)); });
        replicas_->context(round_.round, player_);
        presentation_ = std::make_unique<SimulationPresentation>(api_, *content_);
        auto queued = std::move(inbox_); inbox_.clear();
        for (const auto& packet : queued) replicas_->receive(packet);
    }
}

void SimulationClient::reconcile() {
    if (!replicas_) return;
    for (const auto generation : replicas_->take_reconciled()) {
        const auto found = replicas_->entries().find(generation);
        if (found == replicas_->entries().end()) continue;
        auto& entry = found->second;
        auto& timing = timing_[generation];
        if (entry.player == player_ && ready_generation_) presentation_->correct(entry.prediction->predicted().state());
        if (timing.rig) {
            const auto before = timing.rig->sample(timing.fraction);
            timing.rig->correct(controlled(entry));
            const auto after = timing.rig->sample(timing.fraction);
            for (std::size_t node = 0; node < before.size(); ++node) timing.correction[node] = timing.correction[node] + before[node] - after[node];
        }
        if (timing.initialized) timing.tick = std::max(timing.tick, static_cast<double>(entry.prediction->predicted().state().tick) - 1.);
    }
}

bool SimulationClient::receive(std::string_view packet) {
    if (debug_.enabled() && replicas_ && packet.starts_with("VAI1")) {
        const auto command = read_input_command(packet);
        const auto* own = replicas_->own();
        if (own && own->generation == command.generation)
            debug_.emit("accepted_input", {{"generation", command.generation}, {"sequence", command.sequence},
                {"tick", command.tick}, {"key", static_cast<unsigned>(command.key)}});
    }
    const auto message = packet.starts_with('J') ? read_control(packet) : std::nullopt;
    const auto type = message ? message->value("type", Json{}) : Json{};
    const bool relevant = packet.starts_with("VAF2") || packet.starts_with("VAI1") || packet.starts_with("VAD1") || packet.starts_with("VAC1") || type == "simulation_start" ||
        type == "simulation_repair" || type == "simulation_error" || type == "simulation_epoch"
        || type == "simulation_release" || type == "simulation_stop";
    if (!relevant) return false;
    poll_content();
    if (!replicas_) {
        if (message) {
            if (inbox_.size() >= max_players * 16) throw std::runtime_error("Simulation preparation message queue overflow");
            inbox_.emplace_back(packet);
        }
        return true;
    }
    const auto own_before = replicas_->own() ? replicas_->own()->generation : 0;
    const auto consumed = replicas_->receive(packet);
    if (own_before && !replicas_->own()) {
        if (presentation_->reset() != VMOD_OK) throw std::runtime_error("Could not release a stopped authoritative world");
        ready_generation_ = requested_generation_ = 0; deadline_ = next_begin_ = 0;
        native_result_ = result_started_ = false;
    }
    std::erase_if(timing_, [&](const auto& entry) { return !replicas_->entries().contains(entry.first); });
    reconcile(); return consumed;
}

void SimulationClient::prepare(const vmod_scene_frame& frame, std::uint32_t epoch, std::uint64_t requested_generation,
                               double now, std::optional<double> server_now, double rtt) {
    poll_content();
    if (server_now) clock_offset_ = *server_now - now;
    if (rtt > 0) {
        if (rtt_samples_.empty() || rtt_samples_.back().second != rtt) rtt_samples_.emplace_back(now, rtt);
        else rtt_samples_.back().first = now;
    }
    while (!rtt_samples_.empty() && (rtt_samples_.front().first < now - 2. || rtt_samples_.size() > 64)) rtt_samples_.pop_front();
    rtt_ = rtt_samples_.empty() ? std::max(0., rtt) : std::ranges::min(rtt_samples_, {}, &std::pair<double, double>::second).second;
    if (!round_.simulation_required || !simulation_context_available(round_, player_)) return;
    const auto* participant = round_.participant(player_);
    const bool independent = independent_simulation(round_.mode, round_.phase, participant && participant->connected);
    if (!independent && round_.phase != Phase::preparing && round_.phase != Phase::countdown && round_.phase != Phase::running) return;
    if (!deadline_) deadline_ = now + 10;
    if (!content_ || !replicas_) {
        if (now >= deadline_) throw std::runtime_error("Authoritative simulation data did not finish loading");
        return;
    }
    if (content_->fingerprint != round_.simulation_resources) throw std::runtime_error("Server simulation data does not match this client");
    if (requested_generation != frame.generation || !requested_generation) return;
    if (requested_generation_ != requested_generation) {
        if (ready_generation_ && presentation_->reset() != VMOD_OK) throw std::runtime_error("Could not release the preceding authoritative scene");
        if (preparation_held_ && api_.set_scene_control(api_.context, 0, 0) != VMOD_OK)
            throw std::runtime_error("Could not release the preceding scene preparation");
        preparation_held_ = false;
        ready_generation_ = 0; next_begin_ = 0; deadline_ = now + 10; native_paused_ = false; held_actions_ = 0;
        native_result_ = result_started_ = false;
    }
    epoch_ = epoch; requested_generation_ = requested_generation;
    auto* entry = replicas_->own();
    if (entry && (entry->free_roam != independent || (independent && entry->scene != frame.generation))) {
        replicas_->remove(player_); entry = nullptr;
    }
    if (!entry) {
        if (independent) {
            const auto held = api_.set_scene_control(api_.context, frame.generation, VMOD_SCENE_HOLD);
            if ((held == VMOD_NOT_FOUND || held == VMOD_LIMIT) && now < deadline_) return;
            if (held != VMOD_OK)
                throw std::runtime_error("Could not hold the scene for authoritative preparation");
            preparation_held_ = true;
        }
        if (now >= next_begin_) {
            if (!link_.send(control({{"type", "simulation_begin"}, {"round", round_.round}, {"epoch", epoch},
                {"scene", frame.generation}, {"resources", content_->fingerprint}})))
                throw std::runtime_error("Could not request authoritative world preparation");
            next_begin_ = now + 1.;
        }
        if (now >= deadline_) throw std::runtime_error("Server did not confirm authoritative world preparation");
        return;
    }
    if (entry->epoch != epoch && ready_generation_ != frame.generation) {
        if (now >= deadline_) throw std::runtime_error("Server did not confirm the authoritative scene identity");
        return;
    }
    vmod_scene_actor actor{};
    if (api_.get_scene_actor(api_.context, &actor) != VMOD_OK) return;
    auto render_body = actor.body, render_layers = actor.layers;
    if (!independent && participant && participant->role == RoundRole::hunter) {
        render_body = VMOD_MODEL_HUNTER; render_layers = 0;
    } else if (!independent && participant && participant->infected() && vmod::supports(&api_, VMOD_CAP_INFECTED_OUTFIT)) {
        render_body = VMOD_MODEL_INFECTED; render_layers = 0;
    }
    const bool ready = ready_generation_ == frame.generation;
    if (ready && independent && native_paused_ != (frame.state == VMOD_SCENE_PAUSED)) {
        native_paused_ = frame.state == VMOD_SCENE_PAUSED;
        replicas_->press(native_paused_ ? ActionKey::pause : ActionKey::resume);
    }
    if (ready && frame.mesh_revision == mesh_revision_ && render_body == body_ && render_layers == layers_) return;
    if (vmod::supports(&api_, VMOD_CAP_LOCAL_POSE) && api_.set_local_pose) api_.set_local_pose(api_.context, nullptr);
    presentation_->bind(frame, entry->prediction->predicted(), render_body, render_layers, actor.body | actor.layers);
    const auto status = presentation_->present(++render_sequence_, entry->prediction->predicted().state(), 1, now,
        &entry->prediction->confirmed().state(), !independent && participant && participant->life == Life::waiting);
    if (status == VMOD_NOT_FOUND && !ready && now < deadline_) return;
    if (status != VMOD_OK)
        throw std::runtime_error("Vector could not apply the prepared authoritative world: " + std::to_string(status));
    ready_generation_ = frame.generation;
    mesh_revision_ = frame.mesh_revision; body_ = render_body; layers_ = render_layers;
    if (!ready && !link_.send(control({{"type", "simulation_ready"}, {"generation", entry->generation}})))
        throw std::runtime_error("Could not confirm authoritative presentation readiness");
    if (!ready && independent && frame.state == VMOD_SCENE_PAUSED) {
        native_paused_ = true;
        replicas_->press(ActionKey::pause);
    }
    if (independent && api_.set_scene_control(api_.context, frame.generation, 0) != VMOD_OK)
        throw std::runtime_error("Could not enable independent authoritative scene controls");
    preparation_held_ = false;
}

std::vector<Bounds> SimulationClient::closing_panels() const {
    const auto* own = replicas_ ? replicas_->own() : nullptr;
    if (!own || !ready_generation_) return {};
    const auto& world = own->prediction->predicted();
    const auto& state = world.state();
    if (!state.control.exit_closed) return {};
    const auto progress = std::min(1.f, static_cast<float>(state.tick - state.control.exit_tick) / 12.f);
    std::vector<Bounds> panels;
    for (const auto& door : world.exits()) {
        if (door.trigger) continue;
        auto panel = door.panel;
        panel.height *= progress;
        panels.push_back(panel);
    }
    return panels;
}

void SimulationClient::actor_state(vmod_scene_actor& actor) const {
    if (!replicas_ || !ready_generation_ || !content_) return;
    const auto* entry = replicas_->own();
    if (!entry) return;
    const auto& world = entry->prediction->predicted();
    const auto state = simulation_actor_state(*content_, world.state(), world.controlled_actor());
    actor.flags = state.flags; actor.run_window = state.run_window; actor.direction = state.direction;
    actor.motion_frame = state.motion_frame; actor.motion_step = state.motion_step; actor.motion_divisions = state.motion_divisions;
    actor.contact_count = 0;
}

std::optional<double> SimulationClient::crouch_elapsed() const {
    const auto* entry = replicas_ ? replicas_->own() : nullptr;
    if (!entry || !entry->prediction->predicted().state().control.crouching) return {};
    const auto& state = entry->prediction->predicted().state();
    const auto timing = timing_.find(entry->generation);
    const auto fraction = timing != timing_.end() ? timing->second.fraction : 0.f;
    return (static_cast<double>(state.tick - state.control.crouch_started) + fraction) / simulation_tick_rate;
}

std::vector<HudLabel> SimulationClient::messages(const vmod_scene_frame& frame) const {
    if (!replicas_ || !ready_generation_ || frame.state == VMOD_SCENE_PAUSED) return {};
    const auto* entry = replicas_->own();
    if (!entry || !content_) return {};
    char language[5]{"eng"};
    if (api_.get_menu_language) api_.get_menu_language(api_.context, language);
    return simulation_messages(*content_, entry->prediction->confirmed().state(), frame.design[0], frame.design[1], language);
}

void SimulationClient::observe_free_roam(const vmod_scene_frame& frame, std::string_view level) {
    if (!vmod::supports(&api_, VMOD_CAP_SCENE_AWARDS) || api_.size < offsetof(vmod_api, get_scene_awards)
        + sizeof(api_.get_scene_awards) || !api_.get_scene_awards) return;
    if (frame.generation != roam_generation_ || frame.elapsed_ticks < roam_tick_) {
        roam_collected_ = {};
        roam_generation_ = frame.generation;
        roam_frame_ = 0;
        roam_points_ = 0;
    }
    roam_tick_ = frame.elapsed_ticks;
    vmod_scene_awards sample{};
    if (api_.get_scene_awards(api_.context, &sample) == VMOD_OK && sample.generation == frame.generation
        && sample.sequence == frame.sequence && sample.sequence != roam_frame_ && sample.count <= VMOD_SCENE_AWARD_CAPACITY) {
        roam_frame_ = frame.sequence;
        for (const auto& award : std::span(sample.awards).first(sample.count)) {
            if (award.kind == VMOD_SCENE_AWARD_CUBE) ++roam_collected_.cubes;
            if (award.kind == VMOD_SCENE_AWARD_TRICK) ++roam_collected_.tricks;
        }
    }
    if (frame.state != VMOD_SCENE_FINISHED || roam_points_) return;
    poll_content();
    if (content_) {
        const auto bonus = roam_collected_.completion_bonus(content_->score_totals(level));
        if (bonus) roam_points_ = roam_collected_.points() + bonus;
    }
}

SimulationElectricity SimulationClient::electricity(bool show_catch) const {
    if (!replicas_ || !ready_generation_ || !content_) return {};
    const auto* entry = replicas_->own();
    if (!entry || entry->suppress_pursuer) return {};
    return {entry->generation | (uint64_t{1} << 63), simulation_electricity(*content_, entry->prediction->confirmed().state(),
        entry->prediction->predicted().state(), show_catch)};
}

std::uint32_t SimulationClient::input_actions(std::uint64_t generation) {
    uint32_t mode{}, actions{};
    if (api_.routed_input && api_.routed_input(api_.context, &mode, &actions) == VMOD_OK &&
        (mode == VMOD_INPUT_CUSTOM || mode == VMOD_INPUT_CUSTOM_BACKGROUND)) return actions;
    const auto buttons = input_.sample(api_, generation, true);
    uint32_t result{};
    for (const auto [action, input] : {std::pair{MatchAction::up, VMOD_INPUT_UP}, {MatchAction::down, VMOD_INPUT_DOWN},
                                     {MatchAction::left, VMOD_INPUT_LEFT}, {MatchAction::right, VMOD_INPUT_RIGHT}})
        if (buttons.down(action)) result |= input;
    vmod_input_request request{}; request.keyboard['E' / 32] = 1u << ('E' % 32);
    vmod_input_sample sample{};
    if (api_.sample_input && api_.sample_input(api_.context, &request, &sample) == VMOD_OK && sample.focused
        && (sample.keyboard['E' / 32] & (1u << ('E' % 32)))) result |= VMOD_INPUT_CROUCH;
    return result;
}

void SimulationClient::stamp_ability(Json& message) {
    if (!replicas_ || !ready_generation_) throw std::runtime_error("The authoritative ability scene is not ready");
    replicas_->stamp_ability(message);
}

void SimulationClient::present(const vmod_scene_frame& frame, double now) {
    result_started_ = false;
    if (!round_.simulation_required || (!simulation_context_available(round_, player_) && !presenting_simulation_result(round_))
        || !replicas_ || !ready_generation_ || frame.generation != ready_generation_) return;
    if (frame.mesh_revision != mesh_revision_) {
        const auto previous_mesh = mesh_revision_;
        const auto server_now = clock_offset_ ? std::optional(now + *clock_offset_) : std::nullopt;
        prepare(frame, epoch_, requested_generation_, now, server_now, rtt_);
        if (ready_generation_ != frame.generation || mesh_revision_ != frame.mesh_revision) return;
        if (api_.log) api_.log(api_.context, vmod::view("Authoritative mesh refreshed before draw: generation="
            + std::to_string(frame.generation) + " mesh=" + std::to_string(previous_mesh)
            + "->" + std::to_string(mesh_revision_) + " tick=" + std::to_string(frame.elapsed_ticks)));
    }
    auto* own = replicas_->own();
    if (!own) return;
    if (clock_offset_) {
        const auto server_now = now + *clock_offset_;
        const auto actions = input_actions(frame.generation);
        const auto* member = round_.participant(player_);
        const bool released = own->free_roam ? own->release_at && server_now >= own->release_at
            : round_.phase == Phase::running && member && member->life == Life::running && member->prepared && member->release_at && server_now >= *member->release_at;
        const auto edges = released && own->prediction->predicted().state().outcome == WorldOutcome::running ? actions & ~held_actions_ : 0u;
        held_actions_ = actions;
        for (const auto [mask, key] : {std::pair{VMOD_INPUT_UP, ActionKey::up}, {VMOD_INPUT_LEFT, ActionKey::left},
                                     {VMOD_INPUT_DOWN, ActionKey::down}, {VMOD_INPUT_RIGHT, ActionKey::right}, {VMOD_INPUT_CROUCH, ActionKey::crouch}})
            if (edges & mask) {
                replicas_->press(key);
                if (debug_.enabled()) {
                    const auto& command = own->prediction->pending().back();
                    debug_.emit("predicted_input", {{"generation", command.generation}, {"scene_generation", frame.generation},
                        {"sequence", command.sequence}, {"tick", command.tick}, {"sample_tick", frame.elapsed_ticks},
                        {"key", static_cast<unsigned>(command.key)}});
                }
            }
        for (auto& [generation, entry] : replicas_->entries()) {
            const auto* participant = round_.participant(entry.player);
            if (!entry.free_roam && (!participant || !participant->prepared || !participant->release_at || round_.phase == Phase::preparing)) continue;
            const auto released_at = entry.free_roam ? entry.release_at : *participant->release_at;
            if (!released_at || server_now < released_at) continue;
            auto& timing = timing_[generation];
            const auto prediction_lead = std::clamp(std::ceil(rtt_ * .5 * simulation_tick_rate) + 2., 2., 20.);
            const auto delivery_reserve = rtt_ * std::clamp(rtt_ * simulation_tick_rate - 1., 0., 1.);
            const auto lead = entry.player == player_ ? prediction_lead : std::max(0., prediction_lead - delivery_reserve * simulation_tick_rate);
            const auto desired = std::max(0., (server_now - released_at) * simulation_tick_rate + lead);
            if (!timing.initialized) { timing.tick = desired; timing.previous_time = now; timing.initialized = true; }
            else {
                const auto advance = std::clamp(now - timing.previous_time, 0., .25) * simulation_tick_rate;
                timing.previous_time = now;
                const auto correction = (desired - timing.tick - advance) * (1. - std::exp(-advance / (simulation_tick_rate * .5)));
                timing.tick += advance + std::clamp(correction, -.1 * advance, .1 * advance);
            }
            const auto target = static_cast<std::uint64_t>(std::floor(timing.tick));
            for (unsigned step = 0; step < 16 && entry.prediction->predicted().state().tick < target; ++step) {
                if (!entry.prediction->advance()) break;
                if (entry.player == player_ && !native_result_) presentation_->advance(entry.prediction->predicted().state());
                if (timing.rig && !entry.prediction->predicted().state().control.paused) timing.rig->advance(controlled(entry));
            }
            timing.fraction = static_cast<float>(std::clamp(timing.tick - entry.prediction->predicted().state().tick, 0., 1.));
        }
    }
    replicas_->acknowledge(now);
    if (debug_.enabled() && now >= next_debug_sample_) {
        next_debug_sample_ = now + .2;
        const auto& predicted = own->prediction->predicted().state();
        const auto& confirmed = own->prediction->confirmed().state();
        const auto& movement = predicted.actors[own->prediction->predicted().controlled_actor() - 1].movement;
        const auto position = movement.skeleton.nodes[content_->assets.skeleton.require("NPivot")].current;
        debug_.emit("own_world", {{"generation", own->generation}, {"scene_generation", frame.generation},
            {"sample_tick", frame.elapsed_ticks}, {"predicted_tick", predicted.tick}, {"confirmed_tick", confirmed.tick},
            {"confirmed_sequence", own->prediction->confirmed_sequence()}, {"pending_commands", own->prediction->pending().size()},
            {"predicted_outcome", static_cast<unsigned>(predicted.outcome)}, {"confirmed_outcome", static_cast<unsigned>(confirmed.outcome)},
            {"dead", movement.dead}, {"x", position.x}, {"y", position.y}, {"move", movement.playback.move},
            {"motion_frame", current_move_frame(movement.playback)}});
    }
    if (native_result_) return;
    const auto fraction = timing_[own->generation].fraction;
    for (const auto& [generation, entry] : replicas_->entries()) {
        if (entry.level == own->level && entry.prediction)
            presentation_->observe_cosmetics(entry.prediction->confirmed().state(), entry.player == player_);
    }
    const auto status = presentation_->present(++render_sequence_, own->prediction->predicted().state(), fraction, now,
        &own->prediction->confirmed().state(), !own->free_roam && round_.participant(player_)
            && round_.participant(player_)->life == Life::waiting);
    if (status == VMOD_NOT_FOUND) return;
    if (status != VMOD_OK)
        throw std::runtime_error("Vector rejected simulation frame: status=" + std::to_string(status)
            + " tick=" + std::to_string(own->prediction->predicted().state().tick)
            + " zoom=" + std::to_string(own->prediction->predicted().state().camera.zoom));
    const auto& confirmed = own->prediction->confirmed().state();
    if (own->free_roam && !native_paused_ && frame.state != VMOD_SCENE_PAUSED && confirmed.outcome != WorldOutcome::running
        && !confirmed.control.paused && confirmed.outcome_delay == 0 && own->prediction->predicted().state().outcome == confirmed.outcome) {
        const auto result = api_.scene_actor_action(api_.context, frame.generation, VMOD_ACTOR_SIMULATION_RESULT);
        if (result == VMOD_LIMIT || result == VMOD_NOT_FOUND) return;
        if (result != VMOD_OK) throw std::runtime_error("Vector could not present the confirmed authoritative result");
        native_result_ = result_started_ = true;
    }
}

std::optional<Pose> SimulationClient::remote_pose(PlayerId player, const PlayerState& state, double now, MotionCatalog* motion) {
    if (!replicas_ || !state.mesh) return {};
    auto* entry = replicas_->find(player);
    if (!entry || entry->level != state.level || (entry->epoch != state.epoch && entry->scene != state.simulation_scene)) return {};
    const auto& world = entry->prediction->predicted();
    const auto& actor = world.state().actors[world.controlled_actor() - 1];
    if (!actor.visible) return {};
    auto& timing = timing_[entry->generation];
    const auto role = round_.presentation_role(player);
    const auto render_body = role == RoundRole::infected ? static_cast<unsigned>(VMOD_MODEL_INFECTED)
        : role == RoundRole::hunter ? static_cast<unsigned>(VMOD_MODEL_HUNTER) : state.appearance & 3u;
    const auto render_layers = role == RoundRole::runner ? state.appearance & ~3u : 0u;
    const auto recipe = render_body | (render_layers << 8);
    if (!timing.rig || timing.appearance != recipe || timing.mesh != state.mesh_hash) {
        std::map<std::string, Vector3> positions;
        if (timing.rig) {
            const auto before = timing.rig->sample(timing.fraction);
            for (std::size_t node = 0; node < before.size(); ++node)
                positions.emplace(timing.rig->definition().nodes[node].name, before[node] + timing.correction[node]);
        }
        const auto names = state.mesh->at("node_names").get<std::vector<std::string>>();
        timing.rig = std::make_unique<PresentationRig>(content_->assets.skeleton,
            simulation_render_skeleton(*content_, render_body, render_layers, state.appearance, names), actor.movement.skeleton);
        timing.appearance = recipe; timing.correction.assign(timing.rig->current().size(), {});
        for (std::size_t node = 0; node < timing.rig->current().size(); ++node) {
            const auto found = positions.find(timing.rig->definition().nodes[node].name);
            if (found != positions.end()) timing.correction[node] = found->second - timing.rig->current()[node];
        }
        if (timing.mesh != state.mesh_hash) {
            timing.mesh = state.mesh_hash; ++timing.mesh_revision; timing.crouch.reset(); timing.crouch_started = UINT64_MAX;
        }
    }
    auto sampled = timing.rig->sample(timing.fraction);
    const auto decay = static_cast<float>(std::exp(-std::clamp(now - timing.render_time, 0., .25) / .055)); timing.render_time = now;
    for (std::size_t node = 0; node < sampled.size(); ++node) { timing.correction[node] = timing.correction[node] * decay; sampled[node] = sampled[node] + timing.correction[node]; }
    Pose pose; pose.player = player; pose.epoch = state.epoch; pose.level = state.level_hash; pose.mesh = state.mesh_hash;
    pose.sequence = static_cast<uint32_t>(render_sequence_); pose.stamp = now + clock_offset_.value_or(0.);
    for (const auto& name : state.mesh->at("node_names")) {
        const auto node = timing.rig->definition().require(name.get_ref<const std::string&>());
        pose.vertices.push_back({sampled[node].x, sampled[node].y}); pose.depths.push_back(sampled[node].z);
    }
    const auto pivot = sampled[timing.rig->definition().require("NPivot")]; pose.anchor = {pivot.x, pivot.y};
    if (world.state().control.crouching) {
        if (!motion) throw std::runtime_error("Crouch motion data is unavailable");
        if (!timing.crouch) timing.crouch = std::make_unique<ClientCrouch>(api_);
        auto frame = std::make_unique<vmod_scene_frame>();
        frame->generation = entry->generation; frame->sequence = render_sequence_; frame->mesh_revision = timing.mesh_revision;
        frame->point_count = static_cast<std::uint32_t>(pose.vertices.size());
        frame->anchor[0] = static_cast<float>(pose.anchor[0]); frame->anchor[1] = static_cast<float>(pose.anchor[1]);
        if (actor.movement.playback.move.size() >= sizeof(frame->animation)) throw std::runtime_error("Authoritative animation name exceeds SDK capacity");
        std::ranges::copy(actor.movement.playback.move, frame->animation);
        for (std::size_t node = 0; node < pose.vertices.size(); ++node) {
            frame->points[node][0] = static_cast<float>(pose.vertices[node][0]);
            frame->points[node][1] = static_cast<float>(pose.vertices[node][1]); frame->points[node][2] = pose.depths[node];
        }
        vmod_scene_actor metadata{};
        metadata.direction = actor.movement.playback.direction;
        metadata.motion_frame = current_move_frame(actor.movement.playback);
        metadata.motion_step = static_cast<std::uint32_t>(actor.movement.playback.buffer_cursor);
        metadata.motion_divisions = static_cast<std::uint32_t>(actor.movement.playback.buffer.size());
        const auto started = world.state().control.crouch_started;
        const auto elapsed = (static_cast<double>(world.state().tick - started) + timing.fraction) / simulation_tick_rate;
        const auto phase = crouch_animation_time(elapsed);
        if (!timing.crouch->shape(*frame, metadata, *state.mesh, *motion, phase, crouch_weight(elapsed), timing.crouch_started != started))
            throw std::runtime_error("Could not render authoritative remote crouch");
        timing.crouch_started = started;
        for (std::size_t node = 0; node < pose.vertices.size(); ++node) {
            const auto* point = timing.crouch->point(static_cast<std::uint32_t>(node));
            pose.vertices[node] = {point[0], point[1]}; pose.depths[node] = point[2];
        }
    }
    return pose;
}

void SimulationClient::remove(PlayerId player) { if (replicas_) replicas_->remove(player); }

Json SimulationClient::diagnostics() const {
    Json report{{"ready_generation", ready_generation_}, {"worlds", Json::array()}};
    if (replicas_) for (const auto& [generation, entry] : replicas_->entries()) report["worlds"].push_back({{"player", entry.player},
        {"generation", generation}, {"predicted_tick", entry.prediction->predicted().state().tick}, {"confirmed_tick", entry.prediction->confirmed().state().tick},
        {"pending_commands", entry.prediction->pending().size()}, {"reconciliations", entry.reconciliations}, {"repairs", entry.repairs}, {"needs_repair", entry.needs_repair}});
    return report;
}

}