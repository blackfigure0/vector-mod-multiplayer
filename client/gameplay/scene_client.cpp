#include "scene_text.hpp"
#include "scene_client.hpp"
#include "simulation/simulation_lifecycle.hpp"

#include "replication/actor_skeleton.hpp"
#include "ui/hud/hunter_cooldown.hpp"
#include "gameplay/levels.hpp"
#include "protocol/activity_wire.hpp"
#include "ui/menu/panel_text.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <cmath>
#include <memory>
#include <numbers>
#include <stdexcept>
#include <utility>

namespace multiplayer {
using namespace scene_detail;

namespace {
std::optional<Pose> frozen_pose(const vmod_scene_frame& frame, const PlayerState& state,
                                PlayerId player, std::uint32_t sequence, double stamp) {
    if (!state.mesh || !frame.point_count || frame.point_count > max_vertices) return {};
    Pose pose;
    pose.player = player; pose.epoch = state.epoch; pose.sequence = sequence; pose.stamp = stamp;
    pose.level = state.level_hash; pose.mesh = state.mesh_hash;
    pose.anchor = {frame.anchor[0], frame.anchor[1]};
    for (const auto& point : std::span(frame.points).first(frame.point_count)) {
        pose.vertices.push_back({point[0], point[1]});
        if (state.mesh->contains("node_names")) pose.depths.push_back(point[2]);
    }
    const auto packet = encode_pose(pose);
    return packet ? decode_pose(*packet) : std::nullopt;
}

constexpr std::size_t frame_message_limit = 16;
constexpr auto frame_message_time = std::chrono::milliseconds(1);
std::string frame_level(const vmod_scene_frame& frame) {
    const auto name = bounded_text(frame.level, sizeof(frame.level));
    if (name.size() <= 4) return {};
    auto file = std::string(name);
    std::ranges::transform(file, file.begin(), [](unsigned char c) {
        return static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
    });
    if (!file.ends_with(".xml") || !std::ranges::all_of(file, [](char c) {
            return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '.';
        })) return {};
    auto result = file + "|player";
    return blocked_level(result) ? std::string{} : result;
}

Json mesh_metadata(const vmod_scene_mesh& mesh) {
    if (!mesh.point_count || mesh.point_count > VMOD_SCENE_POINTS || mesh.triangle_count > VMOD_SCENE_PRIMITIVES
        || mesh.capsule_count > VMOD_SCENE_PRIMITIVES) return {};
    auto triangles = Json::array(), capsules = Json::array(), names = Json::array();
    for (std::uint32_t i = 0; i < mesh.triangle_count; ++i) {
        const auto& p = mesh.triangles[i].points;
        triangles.push_back(Json::array({p[0], p[1], p[2]}));
    }
    for (std::uint32_t i = 0; i < mesh.capsule_count; ++i) {
        const auto& p = mesh.capsules[i];
        capsules.push_back(Json::array({p.start, p.end, p.radius, p.start_margin, p.end_margin}));
    }
    for (std::uint32_t i = 0; i < mesh.point_count; ++i) {
        names.push_back(bounded_text(mesh.names[i], sizeof(mesh.names[i])));
    }
    auto result = normalize_mesh({{"count", mesh.point_count}, {"triangles", std::move(triangles)},
                                  {"capsules", std::move(capsules)}, {"node_names", std::move(names)}});
    return result ? std::move(*result) : Json{};
}

}

unsigned SceneClient::wardrobe_code(const vmod_scene_actor& actor) noexcept {
    auto layers = actor.layers;
    if (actor.body == VMOD_MODEL_HELPER) layers &= ~(VMOD_MODEL_CAP | VMOD_MODEL_SHIRT);
    if (actor.body == VMOD_MODEL_GIRL) layers &= ~VMOD_MODEL_TAIL;
    const auto code = actor.body | layers;
    return actor.body <= VMOD_MODEL_GIRL && valid_appearance(code) ? code : 0;
}

void SceneClient::set_motion(const std::filesystem::path& index, const std::filesystem::path& clips) {
    if (motion_ || motion_loading_.valid()) return;
    motion_loading_ = std::async(std::launch::async, [index, clips] {
        return std::make_unique<MotionCatalog>(index, clips, MotionCatalog::Loading::background);
    });
}

#ifdef MULTIPLAYER_SIMULATION
void SceneClient::set_simulation(const std::filesystem::path& directory) {
    if (!simulation_) simulation_ = std::make_unique<SimulationClient>(api_, link_, directory);
}
#endif

bool SceneClient::motion_ready() {
    if (motion_loading_.valid() && motion_loading_.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        motion_ = motion_loading_.get();
    }
    return static_cast<bool>(motion_);
}

void SceneClient::peer(const Json& message, double now) {
    const auto value = integer(message.value("player", Json{}), UINT16_MAX);
    if (!value || !*value || *value == player_) return;
    const auto id = static_cast<PlayerId>(*value);
    const auto state = read_state(message.value("state", Json{}));
    if (!state) return;
    auto current = remotes_.find(id);
    if (current == remotes_.end()) {
        if (remotes_.size() < max_players) {
            remotes_.emplace(id, Remote{*state, {}, {}, native_names(state->mesh)});
            roster_changed_ = true;
        }
        return;
    }
    auto& remote = current->second;
    if (state->epoch < remote.state.epoch) return;
    if (state->epoch != remote.state.epoch || state->level != remote.state.level
        || state->mesh_hash != remote.state.mesh_hash) {
        remote.poses = {};
        remote.last_visible.reset();
        remote.chevrons = {};
        remote.visible_last_draw = false;
        remote.resume_pose.reset();
        remote.resume_sequence.reset();
        if (state->mesh_hash != remote.state.mesh_hash) remote.native_names = native_names(state->mesh);
    } else if (independent_simulation(mode_, id) && state->paused != remote.state.paused) {
        remote.poses = {};
        remote.resume_pose = state->paused ? std::nullopt
            : remote.state.pause_pose ? remote.state.pause_pose : remote.last_visible;
        remote.resume_sequence = state->paused ? std::nullopt : remote.state.pause_sequence
            ? remote.state.pause_sequence : remote.resume_pose ? std::optional(remote.resume_pose->sequence) : std::nullopt;
        remote.resume_until = now + .75;
    }
    roster_changed_ = roster_changed_ || state->name != remote.state.name || state->level != remote.state.level;
    remote.state = *state;
}

void SceneClient::population(const Json& message) {
    if (!player_) return;
    const auto value = read_population(message);
    if (!value || value->revision <= population_.revision) return;
    population_ = *value;
    if (vmod::supports(&api_, VMOD_CAP_POPULATION) && api_.set_population) {
        static_assert(level_count == VMOD_POPULATION_LEVEL_COUNT);
        vmod_population cards{};
        std::ranges::copy(population_.levels, cards.levels);
        api_.set_population(api_.context, &cards);
    }
}

std::optional<Pose> SceneClient::pause_snapshot(const vmod_scene_frame& frame, const PlayerState& state) {
    const auto fits = [&](const Pose& pose) {
        auto candidate = state; candidate.pause_pose = pose;
        return control(write_state(candidate)).size() <= max_control_size - 128;
    };
    auto snapshot = frozen_pose(frame, state, player_, sequence_, simulation_clock_.seconds());
    if (snapshot && fits(*snapshot)) return snapshot;
    ++pause_snapshot_fallbacks_;
    if (api_.log) api_.log(api_.context, vmod::view("Paused pose was not encodable; retaining the last valid scene pose."));
    if (!last_captured_pose_ || !matches(*last_captured_pose_, state) || !encode_pose(*last_captured_pose_)) return {};
    snapshot = last_captured_pose_;
    snapshot->sequence = sequence_;
    snapshot->stamp = simulation_clock_.seconds();
    return fits(*snapshot) ? snapshot : std::nullopt;
}

std::optional<std::string> SceneClient::update_local(const vmod_scene_frame& frame, bool hunter_capable, const vmod_scene_actor& actor) {
    if (frame.state == VMOD_SCENE_LOADING && game_.restarting() && local_) return local_->level;
    auto level = frame_level(frame);
    const bool scene = frame.state == VMOD_SCENE_PLAYING || frame.state == VMOD_SCENE_PAUSED
        || frame.state == VMOD_SCENE_DEAD || frame.state == VMOD_SCENE_FINISHED;

    if (local_ && local_->menu && frame.state != VMOD_SCENE_MENU && (!scene || !frame.point_count || level.empty())) {
        return std::string{};
    }
    if (!scene) level.clear();
    const auto revision = level.empty() ? 0 : frame.mesh_revision;
    const bool infection_capable = vmod::supports(&api_, VMOD_CAP_LOCAL_RUN_SPEED);
    const bool changed = !local_ || generation_ != frame.generation || local_->level != level || mesh_revision_ != revision
        || local_->hunter != hunter_capable || local_->infection != infection_capable || local_->name != nickname_ || local_->menu != (frame.state == VMOD_SCENE_MENU);
    const bool paused = frame.state == VMOD_SCENE_PAUSED && !level.empty();
    if (!changed) {
        if (local_->paused != paused) {
            auto state = *local_;
            state.paused = paused;
            state.pause_sequence = paused && independent_simulation(mode_, player_) ? std::optional(sequence_) : std::nullopt;
            state.pause_pose = paused && independent_simulation(mode_, player_)
                ? pause_snapshot(frame, state) : std::nullopt;
            pose_schedule_.reset();
            if (!require_submission(send_room_control({{"type", "state"}, {"state", write_state(state)}}))) return std::nullopt;
            local_ = std::move(state);
        }
        return level;
    }
    PlayerState state;
    state.level = level;
    state.level_hash = digest(level);
    state.epoch = ++epoch_;
    state.name = nickname_;
    state.menu = frame.state == VMOD_SCENE_MENU;
    state.paused = paused;
    if (paused && independent_simulation(mode_, player_)) state.pause_sequence = sequence_;
#ifdef MULTIPLAYER_SIMULATION
    state.simulation_scene = level.empty() ? 0 : frame.generation;
#endif
    if (local_ && local_->menu && !level.empty()) appearance_ = wardrobe_code(actor);
    state.appearance = appearance_;
    state.level_control = state.one_life = true;
    state.hunter = hunter_capable;
    state.infection = infection_capable;
    if (revision && frame.point_count) {
        if (!mesh_scratch_) mesh_scratch_ = std::make_unique<vmod_scene_mesh>();
        if (api_.get_scene_mesh(api_.context, revision, mesh_scratch_.get()) == VMOD_OK) {
            auto metadata = mesh_metadata(*mesh_scratch_);
            if (!metadata.is_null()) {
                state.mesh_hash = digest(control(metadata));
                state.mesh = std::move(metadata);
            }
        }
    }
    if (paused && independent_simulation(mode_, player_) && state.mesh) {
        state.pause_pose = pause_snapshot(frame, state);
    }
    if (!require_submission(send_room_control({{"type", "state"}, {"state", write_state(state)}}))) return std::nullopt;
    generation_ = frame.generation;
    mesh_revision_ = !revision || state.mesh ? revision : 0;
    if (!local_ || local_->level != level) {
        display_level_ = level_index(level);
        roster_changed_ = true;
    }
    local_ = std::move(state);
    return level;
}

void SceneClient::send_frame(const vmod_scene_frame& frame, const vmod_scene_actor& actor, double now) {
    if (authoritative_simulation(mode_, player_)) return;
    const bool pose_due = pose_schedule_.due(simulation_clock_.seconds(), frame.elapsed_ticks);
    if (!local_ || (local_->paused && independent_simulation(mode_, player_)) || !local_->mesh
        || frame.sequence == last_frame_ || !pose_due || !frame.point_count
        || frame.point_count > max_vertices || local_->level.empty() || frame.state == VMOD_SCENE_LOADING) return;
    const auto* member = active(mode_.phase) && mode_.level == local_->level ? mode_.participant(player_) : nullptr;
    if (member && member->life == Life::waiting) return;
    Pose pose;
    pose.player = player_;
    pose.epoch = local_->epoch;
    pose.sequence = ++sequence_;
    pose.stamp = simulation_clock_.seconds();
    pose.level = local_->level_hash;
    pose.mesh = local_->mesh_hash;
    pose.anchor = {frame.anchor[0], frame.anchor[1]};
    pose.vertices.reserve(frame.point_count);
    pose.depths.reserve(frame.point_count);
    for (std::uint32_t i = 0; i < frame.point_count; ++i) {
        const auto* point = crouch_.visible() ? crouch_.point(i) : frame.points[i];
        pose.vertices.push_back({point[0], point[1]});
        pose.depths.push_back(point[2]);
    }
    hunter_.aim(pose, *local_->mesh, actor.run_window != 0, bounded_text(frame.animation, sizeof(frame.animation)), now);
    auto data = motion_ && !crouch_.visible()
        ? motion_->compress(pose, *local_->mesh, bounded_text(frame.animation, sizeof(frame.animation)),
        actor.motion_frame, actor.motion_step, actor.motion_divisions, actor.direction,
        mode_.simulation_required && independent_simulation(mode_, player_)) : std::nullopt;
    const bool compact = data.has_value();
    if (!data) data = encode_pose(pose);
    if (data) {
        const auto payload_bytes = data->size();
        const bool packed = data->starts_with("VMS2");
        last_captured_pose_ = pose;
        if (trace_relay_packets_) last_relay_packet_ = *data;
        auto packet = scoped_session_ ? activity_datagram(activity_generation_, *data) : std::move(data);
        if (packet) {
            ++(compact ? compact_pose_submissions_ : full_pose_submissions_);
            pose_submission_bytes_ += packet->size();
            pose_payload_bytes_ += payload_bytes;
            packed_pose_submissions_ += packed;
            if (packet->size() < pose_sizes_.size()) ++pose_sizes_[packet->size()];
            link_.pose(std::move(*packet));
        }
    }
    last_frame_ = frame.sequence;
    pose_schedule_.sent(simulation_clock_.seconds(), frame.elapsed_ticks);
}

bool SceneClient::send_series_sample(const vmod_scene_frame& frame, std::string_view level, double now, double server_time) {
    const bool terminal = frame.state == VMOD_SCENE_FINISHED || frame.state == VMOD_SCENE_DEAD;
    if (activity_withdrawn_ || !local_ || level.empty() || (frame.state != VMOD_SCENE_PLAYING && !terminal)
        || !game_.running() || !vmod::supports(&api_, VMOD_CAP_SCENE_AWARDS)
        || api_.size < offsetof(vmod_api, get_scene_awards) + sizeof(api_.get_scene_awards) || !api_.get_scene_awards) return true;
    if (!mode_.match || mode_.match->phase != MatchPhase::playing) return true;
    const auto sequence = mode_.round;
    if (!sequence) return true;
    if (series_round_ != sequence || series_epoch_ != local_->epoch) {
        series_round_ = sequence;
        series_epoch_ = local_->epoch;
        next_series_sample_ = 0.;
        series_frame_ = 0;
        pending_series_awards_.clear();
    }
    vmod_scene_awards sample{};
    if (api_.get_scene_awards(api_.context, &sample) != VMOD_OK || sample.generation != frame.generation
        || sample.sequence != frame.sequence || sample.count > VMOD_SCENE_AWARD_CAPACITY
        || !std::isfinite(sample.position[0]) || !std::isfinite(sample.position[1])) return true;
    const auto position = Point{sample.position[0], sample.position[1]};
    if (sample.sequence != series_frame_) {
        series_frame_ = sample.sequence;
        for (const auto& award : std::span(sample.awards).first(sample.count)) {
            if (pending_series_awards_.size() == VMOD_SCENE_AWARD_CAPACITY) break;
            const auto kind = award.kind == VMOD_SCENE_AWARD_CUBE ? "cube" : "trick";
            pending_series_awards_.push_back({{"kind", kind}, {"tick", sample.tick}, {"at", position},
                {"site", Point{award.site[0], award.site[1]}}, {"item", bounded_text(award.item, sizeof(award.item))},
                {"animation", bounded_text(frame.animation, sizeof(frame.animation))}});
        }
    }
    if (terminal ? pending_series_awards_.empty() : now < next_series_sample_) return true;
    auto awards = std::exchange(pending_series_awards_, Json::array());
    next_series_sample_ = now + .08;
    return require_submission(send_room_control({{"type", "series_sample"}, {"round", sequence}, {"epoch", local_->epoch},
        {"stamp", server_time}, {"tick", sample.tick}, {"at", position}, {"awards", std::move(awards)},
        {"animation", bounded_text(frame.animation, sizeof(frame.animation))}}));
}

void SceneClient::poll(double now) {
    const auto started = std::chrono::steady_clock::now();
    last_poll_messages_ = 0;
    if (match_cancellation_until_ && now >= *match_cancellation_until_) dismiss_match_cancellation();
    if (motion_) {
        const auto error = motion_->take_load_error();
        if (!error.empty() && api_.log) api_.log(api_.context, vmod::view(error));
    }
    if (worker_generation_ != link_.launch_generation()) {
        worker_generation_ = link_.launch_generation();
        reset();
        connection_ = Connection::connecting;
    }
    if (connection_ != Connection::idle && connection_ != Connection::leaving) {
        const auto deadline = started + frame_message_time;
        for (std::size_t count = 0; count < frame_message_limit; ++count) {
            double queued_seconds{};
            const auto message = link_.next_message(&queued_seconds);
            if (!message) break;
            const auto consumed = std::chrono::steady_clock::now();
            const auto arrival = now + std::chrono::duration<double>(consumed - started).count() - queued_seconds;
            try { receive(*message, now, arrival); }
            catch (const std::exception& error) { fail_connection(Notice::room_data_failed, error.what()); return; }
            ++last_poll_messages_;
            if (std::chrono::steady_clock::now() >= deadline || last_poll_messages_ == frame_message_limit) {
                ++poll_budget_hits_;
                break;
            }
        }
    }
    if (online_server_.connected_players && now - online_sample_at_ > 5.) {
        online_server_.ping_ms.reset();
        online_server_.connected_players.reset();
    }
    if (connection_ != Connection::idle && !link_.live()) {
        if (const auto failure = link_.take_failure()) {
            const auto notice = online_notice(failure->reason, failure->diagnostic);
            fail_connection(notice == Notice::none ? Notice::disconnected : notice, failure->diagnostic);
        } else {
            fail_connection(Notice::disconnected);
        }
    } else if (connection_ == Connection::leaving && now >= departure_deadline_) {
        fail_connection(Notice::departure_timeout);
    }
    if (!link_.live()) link_.ready_to_start();
    if ((!player_ || activity_withdrawn_) && now >= next_cleanup_retry_) {
        game_.release_match_presentation();
        next_cleanup_retry_ = now + .25;
    }
    last_poll_seconds_ = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
}

void SceneClient::tick(const vmod_scene_frame& frame, double now, std::optional<MatchPrompt> match, std::string_view searching,
                       bool post_match) {
    if (frame.generation < observed_scene_generation_) return;
    observed_scene_generation_ = frame.generation;
    if (connection_ != Connection::joined || !link_.live() || link_.reconnecting()) return;
    simulation_clock_.advance(frame.elapsed_ticks, frame.seconds);
    if (frame.state == VMOD_SCENE_MENU && entered_level_) reset_activity(true);
    match_prompt_ = match;
    searching_mode_ = searching;
    post_match_overlay_ = post_match;
    if (now >= next_ping_) {
        next_ping_ = now + 1.;
        const auto token = ping_token_ + 1;
        if (send_room_control({{"type", "time_ping"}, {"token", token}})) {
            ping_sent_ = LocalTime{now};
            ping_token_ = token;
        }
    }
    vmod_scene_actor actor{};
    const bool have_actor = api_.get_scene_actor(api_.context, &actor) == VMOD_OK;
#ifdef MULTIPLAYER_SIMULATION
    if (have_actor && simulation_ && authoritative_simulation(mode_, player_)) simulation_->actor_state(actor);
#endif
    const auto level = update_local(frame, (have_actor && actor.can_disable_bot)
        || (local_ && local_->hunter && frame.generation == generation_ && frame.state != VMOD_SCENE_MENU), actor);
    if (!level || !link_.live() || link_.reconnecting()) return;
    const auto& key = *level;
    if (!key.empty()) entered_level_ = true;
#ifdef MULTIPLAYER_SIMULATION
    if (simulation_ && !key.empty() && activity_scope_ <= 1 && !mode_.match
        && (frame.state == VMOD_SCENE_PLAYING || frame.state == VMOD_SCENE_FINISHED)) {
        try { simulation_->observe_free_roam(frame, key); }
        catch (const std::exception& error) { fail_connection(Notice::update_failed, error.what()); return; }
    }
#endif
    const auto estimated_server_now = server_clock_.at(LocalTime{now});
    const auto server_time = estimated_server_now ? std::optional(estimated_server_now->seconds) : std::nullopt;
    if (!authoritative_simulation(mode_, player_) && have_actor && server_time && !send_series_sample(frame, key, now, *server_time)) return;
    if (!activity_withdrawn_ && !game_.set_trick_access(true)) {
        fail_connection(Notice::update_failed, "Vector could not enable multiplayer trick access.");
        return;
    }
    if (authoritative_simulation(mode_, player_)) {
#ifdef MULTIPLAYER_SIMULATION
        if (!simulation_) { fail_connection(Notice::update_failed, "This server requires the authoritative client data bundle."); return; }
        game_.external_simulation(true, simulation_->ready_generation());
#else
        fail_connection(Notice::update_failed, "This server requires an authoritative client build."); return;
#endif
    } else game_.external_simulation(false, 0);
    if (!activity_withdrawn_) game_.tick(frame, key, mode_, player_, now, server_time);
#ifdef MULTIPLAYER_SIMULATION
    if (simulation_ && authoritative_simulation(mode_, player_) && local_) {
        try {
            simulation_->context(mode_, player_);
            const auto* participant = mode_.participant(player_);
            const auto requested = independent_simulation(mode_.mode, mode_.phase, participant && participant->connected)
                && !key.empty() ? frame.generation : game_.external_requested_generation();
            if (simulation_context_available(mode_, player_))
                simulation_->prepare(frame, local_->epoch, requested, now, server_time, rtt_);
        } catch (const std::exception& error) { fail_connection(Notice::update_failed, error.what()); return; }
    }
#endif
    if (!activity_withdrawn_ && !game_.tutorial_policy_ready()) {
        fail_connection(Notice::tutorial_policy_failed);
        if (api_.log) api_.log(api_.context, vmod::view(status_));
        return;
    }
    if (!send_round_events()) return;
    if (have_actor && server_time && local_ && local_->mesh) {
        const auto actions = hunter_.actions(frame, actor, mode_, player_, game_.running(), now, *server_time);
        if (!authoritative_simulation(mode_, player_)) {
            if (motion_) crouch_.update(frame, actor, *local_->mesh, *motion_, mode_, player_, game_.running(), now);
            if (const auto sample = hunter_.sample(frame, actor, *local_->mesh, mode_, local_->epoch, *server_clock_.offset(), now,
                                                  crouch_.protected_pose(), !actions.empty())) {
                auto packet = scoped_session_ ? activity_datagram(activity_generation_, *sample) : sample;
                if (!require_submission(packet && link_.send(std::move(*packet)))) return;
            }
        }
        for (auto event : actions) {
#ifdef MULTIPLAYER_SIMULATION
            if (simulation_ && authoritative_simulation(mode_, player_)) {
                if (event.at("kind") != "shoot") continue;
                try { simulation_->stamp_ability(event); }
                catch (const std::exception& error) { fail_connection(Notice::update_failed, error.what()); return; }
            }
#endif
            if (!require_submission(send_room_control(event))) return;
            last_hunter_action_ = event;
            last_hunter_action_["local_at"] = now;
            last_hunter_action_["activity"] = activity_scope_;
            last_hunter_action_["animation"] = bounded_text(frame.animation, sizeof(frame.animation));
            last_hunter_action_["run_window"] = actor.run_window;
        }
    } else {
        hunter_.reset();
        crouch_.reset();
    }
    send_frame(frame, actor, now);
    const bool in_game = !key.empty() && (frame.state == VMOD_SCENE_PLAYING || frame.state == VMOD_SCENE_DEAD
        || frame.state == VMOD_SCENE_FINISHED);
    match_buttons_ = match_input_.sample(api_, frame.generation, in_game);
    if (!match_buttons_.down(MatchAction::hud)) match_details_hud_.close();
    if (before_drawn_frame_ != std::pair{frame.generation, frame.sequence} || key.empty()) draw(frame, actor, key, now, match, searching, post_match);
}

void SceneClient::before_draw(std::uint64_t generation, double now) {
    if (!before_draw_enabled_ || connection_ != Connection::joined || !link_.live() || link_.reconnecting()
        || !local_ || local_->level.empty() || generation != generation_) return;
    vmod_scene_frame frame{};
    if (api_.get_scene_frame(api_.context, &frame) != VMOD_OK || frame.generation != generation) return;
#ifdef MULTIPLAYER_SIMULATION
    if (simulation_ && authoritative_simulation(mode_, player_)
        && (simulation_context_available(mode_, player_) || presenting_simulation_result(mode_))) {
        try { simulation_->present(frame, now); }
        catch (const std::exception& error) { fail_connection(Notice::update_failed, error.what()); return; }
        if (simulation_->result_started()) return;
        if (api_.get_scene_frame(api_.context, &frame) != VMOD_OK || frame.generation != generation) return;
    }
#endif
    if (before_drawn_frame_ == std::pair{generation, frame.sequence} || frame_level(frame) != local_->level) return;
    vmod_scene_actor actor{};
    api_.get_scene_actor(api_.context, &actor);
#ifdef MULTIPLAYER_SIMULATION
    if (simulation_ && authoritative_simulation(mode_, player_)) {
        simulation_->actor_state(actor);
        if (local_->mesh && simulation_->ready_generation() == generation) {
            const auto elapsed = simulation_->crouch_elapsed();
            const auto crouch = motion_ ? crouch_.present_authoritative(frame, actor, *local_->mesh, *motion_, elapsed)
                : elapsed ? VMOD_NOT_SUPPORTED : VMOD_OK;
            if (crouch != VMOD_OK) {
                fail_connection(Notice::update_failed, "Vector could not render authoritative crouch: status=" + std::to_string(crouch)); return;
            }
            const auto aim = hunter_.present_aim(frame, actor, *local_->mesh, now);
            if (aim != VMOD_OK) {
                fail_connection(Notice::update_failed, "Vector could not render authoritative aim: status=" + std::to_string(aim)); return;
            }
            if (api_.get_scene_frame(api_.context, &frame) != VMOD_OK) return;
        }
    }
#endif
    draw(frame, actor, local_->level, now, match_prompt_, searching_mode_, post_match_overlay_);
    before_drawn_frame_ = std::pair{generation, frame.sequence};
}

std::span<const std::string> SceneClient::roster() {
    if (!player_) return {};
    if (!roster_changed_) return roster_;
    const auto description = [](std::string name, std::string_view level) {
        const auto index = level_index(level);
        return std::move(name) + "  -  " + (index ? levels()[*index] : "Menu");
    };
    roster_.clear();
    roster_.reserve(max_players + 1);
    roster_.push_back(description(nickname_ + " (You)", local_ ? std::string_view(local_->level) : std::string_view{}));
    for (const auto& [id, remote] : remotes_) {
        roster_.push_back(description(remote.state.name, remote.state.level));
    }
    roster_changed_ = false;
    return roster_;
}

#ifndef NDEBUG
Json SceneClient::diagnostics() {
    return {{"player_id", player_}, {"level", local_ ? local_->level : std::string{}},
            {"status", status_}, {"rtt_ms", rtt_ * 1000}, {"players", roster()},
            {"mode", have_round_snapshot_ ? Json(name(mode_.mode)) : Json{}}};
}
#endif

}