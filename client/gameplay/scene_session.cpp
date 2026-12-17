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
constexpr double departure_timeout_seconds = 2.;
constexpr double match_cancellation_notice_seconds = 5.;
}

void SceneClient::identify(std::string name, unsigned outfit) {
    roster_changed_ = roster_changed_ || nickname_ != name;
    nickname_ = std::move(name);
    appearance_ = outfit;
}

void SceneClient::reset() {
    reset_activity(false);
    reset_transport_session();
    connection_ = Connection::idle;
    set_status(Notice::none);
}

void SceneClient::reset_rendering() {
    clear_electricity();
    presentation_.reset();
    infection_pulses_ = {};
    chevron_time_.reset();
    clear_projectiles();
    clear_native();
    api_.draw_scene(api_.context, nullptr);
    points_.clear();
    polygons_.clear();
    text_.clear();
    text_styles_.clear();
    native_points_.clear();
    caught_at_.clear();
    visual_round_ = 0;
    replay_clock_ = {};
    before_drawn_frame_.reset();
    drawn_scene_round_ = {};
    match_prompt_.reset();
    searching_mode_.clear();
    post_match_overlay_ = false;
    notifications_.clear();
}

void SceneClient::reset_local_scene() {
    game_.reset();
    hunter_.reset();
    crouch_.reset();
    spectator_.reset();
    match_input_.reset();
    match_buttons_ = {};
    match_details_hud_.close();
    next_cleanup_retry_ = 0;
    local_.reset();
    display_level_.reset();
    roster_changed_ = true;
    simulation_clock_ = {};
    generation_ = last_frame_ = 0;
    mesh_revision_ = 0;
    pose_schedule_.reset();
    last_captured_pose_.reset();
    last_relay_packet_.clear();
    next_series_sample_ = 0;
    series_frame_ = 0;
    series_round_ = series_epoch_ = 0;
    pending_series_awards_.clear();
    entered_level_ = false;
}

void SceneClient::reset_transport_session() {
    player_ = 0;
    departure_deadline_ = 0;
    activity_generation_ = 0;
    activity_scope_ = 0;
    scoped_session_ = false;
    observed_scene_generation_ = 0;
    directory_.reset();
    menu_messages_.clear();
    online_server_ = {};
    online_sample_at_ = 0;
    epoch_ = sequence_ = ping_token_ = 0;
    server_clock_ = {};
    ping_sent_.reset();
    rtt_ = next_ping_ = 0;
}

std::optional<std::string> SceneClient::room_control(const Json& body) const {
    if (scoped_session_) return activity_control(activity_generation_, body);
    try {
        return control(body);
    } catch (const std::invalid_argument&) {
        return std::nullopt;
    }
}

bool SceneClient::send_room_control(const Json& body) {
    auto packet = room_control(body);
    return packet && link_.send(std::move(*packet));
}

void SceneClient::reset_activity(bool withdrawn) {
    reset_local_scene();
    reset_rendering();
#ifdef MULTIPLAYER_SIMULATION
    if (simulation_) simulation_->reset();
#endif
    if (vmod::supports(&api_, VMOD_CAP_POPULATION) && api_.set_population) api_.set_population(api_.context, nullptr);
    population_ = {};
    mode_ = {};
    have_round_snapshot_ = false;
    remotes_.clear();
    activity_withdrawn_ = withdrawn;
}

void SceneClient::cancel_connection() {
    link_.request_stop();
    reset();
}

void SceneClient::set_status(Notice notice, std::string_view diagnostic) {
    match_cancellation_until_.reset();
    status_notice_ = notice;
    status_ = diagnostic.empty() ? notice_text(notice).english : diagnostic;
    if (!diagnostic.empty() && diagnostic != notice_text(notice).english && api_.log)
        api_.log(api_.context, vmod::view(diagnostic));
}

void SceneClient::dismiss_match_cancellation() {
    if (match_cancellation_until_) set_status(Notice::none);
}

void SceneClient::fail_connection(Notice notice, std::string_view diagnostic) {
    cancel_connection();
    set_status(notice, diagnostic);
    if (notice == Notice::online_banned || notice == Notice::moderated)
        server_notices_.push_back({notice, {}, {}});
}

void SceneClient::receive_server_notice(const Json& message, double now) {
    if (server_notices_.size() >= 4) return;
    const auto code = message.value("code", Json{});
    if (code == "match_departure_warning") {
        const auto id = message.value("id", Json{});
        if (id.is_string() && id.get_ref<const std::string&>().size() == 32)
            server_notices_.push_back({Notice::match_departure_warning, id.get<std::string>(), {}});
    } else if (code == "matchmaking_restricted") {
        server_notices_.push_back(matchmaking_restriction_notice(number(message.value("restricted_until", Json{})),
            number(message.value("server_now", Json{})), now));
    }
}

bool SceneClient::request(const Json& body) {
    if (connection_ != Connection::idle && connection_ != Connection::leaving) {
        try {
            if (link_.send(control(body))) {
                set_status(Notice::none);
                return true;
            }
        } catch (const std::invalid_argument& error) {
            set_status(link_.live() ? Notice::submission_failed : Notice::disconnected, error.what());
            return false;
        }
    }
    set_status(link_.live() ? Notice::submission_failed : Notice::disconnected);
    return false;
}

void SceneClient::leave(double now, bool sign_out) {
    if (connection_ == Connection::idle || connection_ == Connection::leaving) return;
    reset();
    if (!link_.live()) {
        set_status(Notice::disconnected);
        return;
    }
    if (!link_.disconnect(sign_out)) {
        fail_connection(Notice::leave_failed);
        return;
    }
    connection_ = Connection::leaving;
    departure_deadline_ = now + departure_timeout_seconds;
    set_status(Notice::leaving);
}

bool SceneClient::require_submission(bool queued) {
    if (queued) return true;
    if (link_.live() && !link_.reconnecting()) {
        fail_connection(Notice::room_data_failed);
    }
    return false;
}

bool SceneClient::send_round_events() {
    auto events = game_.take_events();
    if (events.empty()) return true;
    try {
        std::vector<std::string> packets;
        packets.reserve(events.size());
        for (auto& event : events) {
            if (local_) event["epoch"] = local_->epoch;
            if (mode_.infection.has_value()
                && event.value("type", Json{}) == "one_life_event") {
                event["session"] = mode_.session ? Json(*mode_.session) : Json{};
            }
            auto packet = room_control(event);
            if (!packet) return require_submission(false);
            packets.push_back(std::move(*packet));
        }
        return require_submission(link_.send_batch(std::move(packets)));
    } catch (const std::exception&) {
        fail_connection(Notice::room_data_failed);
        return false;
    }
}

void SceneClient::receive(std::string_view data, double now, double arrival) {
    if (connection_ == Connection::idle || connection_ == Connection::leaving) return;
    if (data.starts_with("VSG1") || data.starts_with("VSR1")) {
        const auto packet = data.starts_with("VSR1") ? read_activity_stream(data) : read_activity_datagram(data);
        if (!packet || packet->generation != activity_generation_) return;
        data = packet->payload;
    } else if (scoped_session_ && !data.starts_with('J')) return;
    if (!data.starts_with('J')) {
        if (connection_ != Connection::joined) return;
#ifdef MULTIPLAYER_SIMULATION
        if (simulation_) {
            simulation_->context(mode_, player_);
            if (simulation_->receive(data)) return;
        }
#endif
        if (motion_ && motion_packet(data)) {
            const auto frame = decode_motion(data);
            if (frame && frame->player != player_) {
                const auto remote = remotes_.find(frame->player);
                if (remote != remotes_.end()) {
                    if (independent_simulation(mode_, frame->player) && remote->second.state.paused) return;
                    if (remote->second.resume_sequence && frame->sequence <= *remote->second.resume_sequence) return;
                    if (auto pose = motion_->expand(*frame, remote->second.state)) {
                        if (remote->second.poses.receive(std::move(*pose), arrival)) {
                            remote->second.resume_pose.reset(); remote->second.resume_sequence.reset();
                        }
                    }
                }
            }
            return;
        }
        auto pose = decode_pose(data);
        if (!pose || pose->player == player_) return;
        const auto remote = remotes_.find(pose->player);
        if (remote != remotes_.end() && matches(*pose, remote->second.state)) {
            if (independent_simulation(mode_, pose->player) && remote->second.state.paused) return;
            if (remote->second.resume_sequence && pose->sequence <= *remote->second.resume_sequence) return;
            if (remote->second.poses.receive(std::move(*pose), arrival)) {
                remote->second.resume_pose.reset(); remote->second.resume_sequence.reset();
            }
        }
        return;
    }
    const auto decoded = read_control(data);
    if (!decoded) return;
    const auto& message = *decoded;
    const auto type = message.value("type", Json{});
    if (type == "activity") {
        const auto generation = activity_generation(message);
        const auto scope = integer(message.value("scope", Json{}), UINT32_MAX);
        if (!generation || !scope || *generation <= activity_generation_) return;
        activity_generation_ = *generation;
        activity_scope_ = *scope;
        scoped_session_ = true;
        if (*scope > 1) dismiss_match_cancellation();
        reset_activity(message.value("kind", Json{}) == "menu");
        return;
    }
    if (type == "welcome" && message.value("server_session", false)) scoped_session_ = true;
    if (scoped_session_ && !type.is_string()) return;
    if (scoped_session_ && !type.get_ref<const std::string&>().starts_with("bridge_")) {
        const auto generation = activity_generation(message);
        if (!generation || *generation != activity_generation_) return;
    }
#ifdef MULTIPLAYER_SIMULATION
    if (simulation_ && connection_ == Connection::joined) {
        simulation_->context(mode_, player_);
        if (simulation_->receive(data)) return;
    }
#endif
    if (type == "bridge_reconnecting") {
        reset();
        connection_ = Connection::reconnecting;
        set_status(Notice::reconnecting);
        menu_messages_.push_back(message);
    } else if (type == "bridge_server_switch") {
        reset();
        connection_ = Connection::connecting;
        set_status(Notice::changing_servers);
        menu_messages_.push_back(message);
    }
    else if (type == "bridge_directory") {
        directory_ = message;
    }
    else if (type == "bridge_server") {
        online_server_.node = text(message.value("id", Json{}));
        online_server_.name = text(message.value("name", Json{}));
        online_server_.manual = message.value("manual", Json{}) == true;
    }
    else if (type == "bridge_notice") {
        receive_server_notice(message, now);
    }
    else if (type == "bridge_discord" || type == "bridge_lobbies" || type == "lobby_directory" || type == "lobby_state" || type == "lobby_error"
             || type == "bridge_lobby_error" || type == "bridge_server_error" || type == "bridge_queue" || type == "bridge_queue_error"
             || type == "post_match_ready" || type == "post_match_done" || type == "post_match_clear" || type == "post_match_error") {
        if (type == "post_match_done" || type == "post_match_clear") dismiss_match_cancellation();
        menu_messages_.push_back(message);
    }
    else if (type == "bridge_status") {
        const auto detail = message.find("text");
        const auto code = message.find("reason");
        const auto diagnostic = detail != message.end() ? text(*detail) : std::string_view{};
        const auto reason = code != message.end() ? text(*code) : std::string_view{};
        set_status(online_notice(reason, diagnostic, Notice::update_failed), diagnostic);
    } else if (type == "welcome" && (connection_ == Connection::connecting || connection_ == Connection::reconnecting)) {
        const auto id = integer(message.value("player", Json{}), UINT16_MAX);
        if (id && *id) {
            player_ = static_cast<PlayerId>(*id);
            if (const auto name = nickname(text(message.value("nickname", Json{}))))
                identify(*name, appearance_);
            connection_ = Connection::joined;
            if (!game_.set_trick_access(true)) {
                fail_connection(Notice::update_failed, "Vector could not enable multiplayer trick access.");
                return;
            }
            set_status(Notice::connected);
        }
    } else if (connection_ != Connection::joined) {
        return;
    } else if (type == "peer") {
        peer(message, now);
    } else if (type == "population") {
        population(message);
    } else if (type == "remove") {
        const auto id = integer(message.value("player", Json{}), UINT16_MAX);
        if (id && remotes_.erase(static_cast<PlayerId>(*id))) roster_changed_ = true;
#ifdef MULTIPLAYER_SIMULATION
        if (id && simulation_) simulation_->remove(static_cast<PlayerId>(*id));
#endif
    } else if (type == "time_pong") {
        const auto stamp = number(message.value("server_time", Json{}));
        if (stamp && *stamp >= 0 && *stamp <= 1e12 && ping_sent_ && integer(message.value("token", Json{}), UINT32_MAX) == ping_token_) {
            rtt_ = server_clock_.observe(*ping_sent_, LocalTime{arrival}, ServerTime{*stamp});
            if (!online_server_.node.empty()) {
                const auto capacity = integer(message.value("capacity", Json{}), server_capacity_limit);
                const auto players = capacity ? integer(message.value("connected_players", Json{}), *capacity) : std::nullopt;
                if (capacity && *capacity && players && rtt_ >= 0 && rtt_ <= 5.) {
                    online_server_.ping_ms = static_cast<unsigned>(rtt_ * 1000. + .5);
                    online_server_.capacity = *capacity;
                    online_server_.connected_players = *players;
                    online_sample_at_ = now;
                }
            }
            ping_sent_.reset();
        }
    } else if (type == "one_life" && player_ && !activity_withdrawn_) {
        const auto state = message.find("state");
        if (state == message.end() || !state->is_object()) return;
        auto snapshot = decode_round_snapshot(*state);
        if (snapshot && std::pair{snapshot->round, snapshot->revision} >= std::pair{mode_.round, mode_.revision}) {
            if (snapshot->match && snapshot->match->phase == MatchPhase::cancelled
                && (!mode_.match || mode_.match->phase != MatchPhase::cancelled || mode_.match->id != snapshot->match->id)) {
                const auto match = state->find("match");
                const auto& error = match != state->end() ? match->value("error", Json{}) : Json{};
                const auto diagnostic = text(error);
                set_status(diagnostic.empty() ? Notice::match_cancelled : legacy_notice(diagnostic, Notice::match_cancelled), diagnostic);
                match_cancellation_until_ = now + match_cancellation_notice_seconds;
            }
            if (have_round_snapshot_) {
                const vmod::Translator translator(localization_, vmod::menu_language(api_));
                notifications_.observe(mode_, *snapshot, player_, now, translator);
            }
            mode_ = std::move(*snapshot);
#ifdef MULTIPLAYER_SIMULATION
            if (simulation_) simulation_->context(mode_, player_);
#endif
            have_round_snapshot_ = true;
            const auto server_now = server_clock_.at(LocalTime{now});
            infection_pulses_.observe(mode_, now, server_now ? std::optional(server_now->seconds) : std::nullopt);
        }
    } else if (type == "load_level" && player_ && !activity_withdrawn_) {
        dismiss_match_cancellation();
        game_.load(message, now);
    } else if (type == "game_control" && player_ && !activity_withdrawn_) {
        const auto& state = message.value("state", Json{});
        if (state.is_object()) {
            const auto load = state.value("load", Json{});
            if (load.is_object() && load.value("phase", Json{}) == "loading") {
                const auto players = load.value("players", Json{});
                if (players.is_object() && players.contains(std::to_string(player_))) game_.load(load, now);
            }
        }
    }
}

}