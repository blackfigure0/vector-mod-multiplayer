#pragma once

#include "replication/client_clock.hpp"
#include "client_hunter.hpp"
#include "client_crouch.hpp"
#include "replication/hunter_presentation.hpp"
#include "presentation/infection_pulses.hpp"
#include "game_round.hpp"
#include "ui/menu/notice.hpp"
#include "presentation/motion.hpp"
#include "ui/hud/match_details_hud.hpp"
#include "match_prompt.hpp"
#include "network/online_request.hpp"
#include "ui/player_opacity.hpp"
#include "spectator.hpp"
#include "replication/replication.hpp"
#include "ui/hud/round_hud.hpp"
#include "ui/hud/round_notifications.hpp"
#include "network/worker_link.hpp"
#ifdef MULTIPLAYER_SIMULATION
#include "simulation_client.hpp"
#endif

#include <future>
#include <memory>

namespace multiplayer {

static_assert(max_players + 1 <= VMOD_HUNTER_EFFECT_LIMIT);
static_assert(hunter_projectile_limit == VMOD_HUNTER_PROJECTILE_LIMIT);

class SceneClient {
public:
    SceneClient(const vmod_api& api, const vmod::Localization& localization, WorkerLink& link)
        : api_(api), localization_(localization), link_(link), game_(api), hunter_(api), crouch_(api), spectator_(api) {}
    void show_hunter_shock(bool enabled) noexcept { show_hunter_shock_ = enabled; }
    void native_models(bool enabled) noexcept { native_models_ = enabled; }
    void player_opacity(const PlayerOpacity& value) noexcept { player_opacity_ = value; }
    void reset();
    void cancel_connection();
    void leave(double now, bool sign_out = false);
    bool request(const Json& body);
    void set_motion(const std::filesystem::path& index, const std::filesystem::path& clips);
#ifdef MULTIPLAYER_SIMULATION
    void set_simulation(const std::filesystem::path& directory);
#endif
    bool motion_ready();
    void poll(double now);
    void tick(const vmod_scene_frame&, double now, std::optional<MatchPrompt> match = {}, std::string_view searching = {},
              bool post_match = false);
    void enable_before_draw() noexcept { before_draw_enabled_ = true; }
    void before_draw(std::uint64_t generation, double now);
    void identify(std::string name, unsigned outfit);
    static unsigned wardrobe_code(const vmod_scene_actor&) noexcept;
    PlayerId player() const noexcept { return player_; }
    std::uint32_t activity_scope() const noexcept { return activity_scope_; }
    std::string_view status() const noexcept { return status_; }
    Notice notice() const noexcept { return status_notice_; }
    void dismiss_match_cancellation();
    std::string_view room_mode() const noexcept {
        return have_round_snapshot_ ? name(mode_.mode) : std::string_view{};
    }
    std::span<const std::string> roster();
    std::optional<Json> take_directory() { return std::exchange(directory_, std::nullopt); }
    std::vector<Json> take_menu_messages() { return std::exchange(menu_messages_, {}); }
    std::vector<ServerNotice> take_server_notices() { return std::exchange(server_notices_, {}); }
    const OnlineConnectionSummary& online_server() const noexcept { return online_server_; }
    Json debug_state(double now) const {
        Json value{{"activity", activity_scope_}, {"activity_generation", activity_generation_}, {"player", player_},
            {"mode", name(mode_.mode)}, {"phase", unsigned(mode_.phase)}, {"round", mode_.round},
            {"running", game_.running()}, {"node", online_server_.node}, {"rtt_ms", rtt_ * 1000},
            {"connection", unsigned(connection_)}, {"status", status_}};
        const auto queue = link_.queue_diagnostics();
        value["worker_queue"] = {{"controls", queue.controls}, {"poses", queue.poses}, {"outgoing", queue.outgoing},
            {"coalesced", queue.coalesced}, {"dropped", queue.dropped}, {"reordered", queue.reordered},
            {"oldest_ms", queue.oldest_seconds * 1000}, {"maximum_residence_ms", queue.maximum_residence_seconds * 1000}};
        value["pose_submissions"] = {{"compact", compact_pose_submissions_}, {"full", full_pose_submissions_},
            {"bytes", pose_submission_bytes_}, {"native_drawn", native_drawn_}};
        value["pose_submissions"]["payload_bytes"] = pose_payload_bytes_;
        value["pose_submissions"]["activity_bytes"] = pose_submission_bytes_ - pose_payload_bytes_;
        value["pose_submissions"]["packed"] = packed_pose_submissions_;
        value["pose_submissions"]["pause_snapshot_fallbacks"] = pause_snapshot_fallbacks_;
        value["pose_submissions"]["size_histogram"] = Json::array();
        for (std::size_t bytes = 0; bytes < pose_sizes_.size(); ++bytes)
            if (pose_sizes_[bytes]) value["pose_submissions"]["size_histogram"].push_back({bytes, pose_sizes_[bytes]});
        if (trace_relay_packets_ && !last_relay_packet_.empty())
            value["relay_packet"] = std::vector<std::uint8_t>(last_relay_packet_.begin(), last_relay_packet_.end());
        if (trace_relay_packets_ && local_ && !last_relay_packet_.empty() && sequence_ % 30 < 6)
            value["relay_state"] = write_state(*local_);
        value["pose_activity"] = {{"crouch_visible", crouch_.visible()}, {"crouch_protected", crouch_.protected_pose()}};
        value["spectator"] = spectator_.debug_state();
        value["rendering"] = {{"native_models", native_models_}, {"hunter_shock", show_hunter_shock_},
            {"opacity_percentages", player_opacity_.percentages}, {"fade_nearby", player_opacity_.fade_nearby},
            {"exclude_pursuers", player_opacity_.exclude_pursuers}, {"polygons", polygons_.size()}};
        value["simulation_lag_ms"] = simulation_clock_.lag() * 1000;
#ifdef MULTIPLAYER_SIMULATION
        if (simulation_) value["authoritative_simulation"] = simulation_->diagnostics();
#endif
        value["poll_ms"] = last_poll_seconds_ * 1000;
        value["poll_messages"] = last_poll_messages_;
        value["poll_budget_hits"] = poll_budget_hits_;
        value["replicas"] = Json::array();
        for (const auto& [id, remote] : remotes_) {
            const auto timing = remote.poses.timing(now);
            value["replicas"].push_back({{"player", id}, {"frames", timing.frames},
                {"arrival_age_ms", timing.arrival_age * 1000}, {"newest_age_ms", timing.newest_age * 1000},
                {"playback_delay_ms", timing.playback_delay * 1000}, {"accepted", timing.accepted}, {"rejected", timing.rejected}});
            value["replicas"].back()["paused"] = remote.state.paused;
            if (remote.last_visible) value["replicas"].back()["visible_anchor"] = remote.last_visible->anchor;
            if (trace_relay_packets_ && remote.last_visible) {
                const auto encoded = encode_pose(*remote.last_visible);
                if (encoded) value["replicas"].back()["visible_pose_digest"] = digest(*encoded);
            }
        }
        if (mode_.match) {
            value["match"] = mode_.match->id;
            const auto* participant = mode_.match->participant(player_);
            const bool assigned = !activity_withdrawn_ && activity_scope_ > 1 && participant && participant->connected
                && participant->life != Life::left && mode_.match->phase != MatchPhase::results
                && mode_.match->phase != MatchPhase::cancelled;
            value["match_activity_generation"] = assigned ? activity_generation_ : 0;
        }
        vmod_scene_actor actor{};
        if (api_.get_scene_actor && api_.get_scene_actor(api_.context, &actor) == VMOD_OK)
            value["actor"] = {{"run_window", actor.run_window}, {"flags", actor.flags}, {"direction", actor.direction},
                {"motion_frame", actor.motion_frame}, {"motion_step", actor.motion_step}, {"motion_divisions", actor.motion_divisions},
                {"camera", {actor.camera[0], actor.camera[1], actor.camera[2]}}};
        vmod_scene_frame frame{};
        if (api_.get_scene_frame && api_.get_scene_frame(api_.context, &frame) == VMOD_OK)
            value["actor"]["animation"] = std::string(frame.animation, std::find(std::begin(frame.animation), std::end(frame.animation), '\0'));
        if (mode_.hunter) {
            value["hunter"] = {{"player", mode_.hunter->hunter}, {"runner_crouch", mode_.hunter->runner_crouch}};
            value["hunter"]["last_action"] = last_hunter_action_;
            if (mode_.hunter->abilities) {
                const auto& ability = *mode_.hunter->abilities;
                value["hunter"]["ability"] = {{"kind", ability.kind == HunterAbility::shoot ? "shoot" : ability.kind == HunterAbility::none ? "none" : "unknown"},
                    {"serial", ability.serial}, {"fired", ability.fired}, {"shot_ready_at", ability.shot_ready_at},
                    {"projectiles", ability.shots.size()}};
            }
        }
        if (const auto local = mode_.players.find(player_); local != mode_.players.end()) {
            value["role"] = local->second.role == RoundRole::hunter ? "hunter" : local->second.role == RoundRole::infected ? "infected" : "runner";
            value["life"] = unsigned(local->second.life);
        }
        return value;
    }
#ifndef NDEBUG
    Json diagnostics();
#endif

private:
    enum class Connection { idle, connecting, joined, reconnecting, leaving };

    void reset_activity(bool withdrawn);
    std::uint64_t activity_generation_{};
    std::uint32_t activity_scope_{};
    bool scoped_session_{};
    std::optional<Json> directory_;
    std::vector<Json> menu_messages_;
    std::vector<ServerNotice> server_notices_;
    OnlineConnectionSummary online_server_;
    double online_sample_at_{};
    struct NativeNames {
        char names[VMOD_SCENE_POINTS][65]{};
    };

    struct NativePoints {
        float points[VMOD_SCENE_POINTS][3]{};
    };

    struct ChevronFade {
        double visibility{};
        double third{};
        bool reversed{};

        void advance(double bonus, double seconds) noexcept;
    };

    struct Remote {
        PlayerState state;
        Replay poses;
        std::optional<Pose> last_visible;
        std::unique_ptr<NativeNames> native_names;
        std::optional<Pose> resume_pose;
        std::optional<std::uint32_t> resume_sequence;
        double resume_until{};
        bool visible_last_draw{};
        ChevronFade chevrons;
    };

    struct VisibleActor {
        PlayerId id;
        const Remote* remote;
        bool shocked;
        float opacity;
        bool native = false;
    };

    static std::unique_ptr<NativeNames> native_names(const std::optional<Json>& mesh);

    void receive(std::string_view data, double now, double arrival);
    void receive_server_notice(const Json&, double now);
    void peer(const Json& message, double now);
    void population(const Json& message);
    void update_caught(double now);
    std::optional<std::string> update_local(const vmod_scene_frame&, bool hunter_capable, const vmod_scene_actor&);
    std::optional<Pose> pause_snapshot(const vmod_scene_frame&, const PlayerState&);
    void send_frame(const vmod_scene_frame&, const vmod_scene_actor&, double now);
    bool send_series_sample(const vmod_scene_frame&, std::string_view level, double now, double server_time);
    std::optional<std::string> room_control(const Json&) const;
    double last_poll_seconds_{};
    std::size_t last_poll_messages_{};
    std::uint64_t poll_budget_hits_{};
    bool send_room_control(const Json&);
    void draw(const vmod_scene_frame&, const vmod_scene_actor&, std::string_view level, double now,
              std::optional<MatchPrompt>, std::string_view searching, bool post_match);
    bool require_submission(bool queued);
    bool send_round_events();
    void set_status(Notice, std::string_view diagnostic = {});
    void fail_connection(Notice, std::string_view diagnostic = {});
    void reset_transport_session();
    void reset_local_scene();
    void reset_rendering();
    void draw_shots(std::uint64_t generation, double now);
    void draw_round_hud(const vmod_scene_frame&, double server_now, const vmod::Translator&);
    void draw_match_details(const vmod_scene_frame&, unsigned count, double server_now,
                            const vmod::Translator& translator);
    void draw_hud_layout(const vmod_scene_frame&, const HudLayout&);
    struct MarkerStyle {
        float scale;
        std::optional<std::array<float, 3>> shimmer;
    };
    void draw_marker(const vmod_scene_frame&, const VisibleActor&, const MarkerStyle&);
    void draw_speed_chevrons(const vmod_scene_frame&, const MarkerStyle&, const ChevronFade&,
                             float x, float y, std::array<float, 4> tint);
    void draw_hunter_cooldown(const vmod_scene_frame&, double server_now, float scale, std::span<const VisibleActor>);
    void draw_infection_pulses(const vmod_scene_frame&, double now, std::span<const VisibleActor>);
    void draw_native(std::span<VisibleActor>, std::uint64_t generation, float base_opacity, bool individual_opacity);
    void clear_native() noexcept;
    void report_player_opacity(vmod_status) noexcept;
    void clear_projectiles() noexcept;
    void draw_electricity(const vmod_scene_frame&, double server_now, std::span<const VisibleActor>);
    void clear_electricity() noexcept;
    void screen_polygon(const vmod_scene_frame&, std::span<const vmod_draw_point>, std::array<float, 4> color);
    void append_pose(const Pose&, const Json& mesh);
    void label(float x, float y, float size, std::string_view text);
    void label(const HudLabel&);
    void polygon(std::span<const vmod_draw_point> points, std::array<float, 4> color = {0.f, 0.f, 0.f, 1.f});

    const vmod_api& api_;
    const vmod::Localization& localization_;
    WorkerLink& link_;
    GameRound game_;
    ClientHunter hunter_;
    Json last_hunter_action_;
    ClientCrouch crouch_;
    HunterPresentation presentation_;
    InfectionPulses infection_pulses_;
    ChevronFade local_chevrons_;
    std::optional<double> chevron_time_;
    std::array<vmod_hunter_effect, VMOD_HUNTER_EFFECT_LIMIT> electric_scratch_{};
    bool electricity_owned_{};
    Spectator spectator_;
    MatchInput match_input_;
    MatchButtons match_buttons_;
    std::unique_ptr<MotionCatalog> motion_;
    std::future<std::unique_ptr<MotionCatalog>> motion_loading_;
#ifdef MULTIPLAYER_SIMULATION
    std::unique_ptr<SimulationClient> simulation_;
#endif
    Connection connection_ = Connection::idle;
    std::uint64_t worker_generation_{};
    PlayerId player_{};
    bool entered_level_{};
    bool activity_withdrawn_{};
    double departure_deadline_{};
    double next_cleanup_retry_{};
    std::map<PlayerId, Remote> remotes_;
    std::string nickname_ = "Player";
    std::vector<std::string> roster_;
    bool roster_changed_ = true;
    unsigned appearance_{};
    std::string status_;
    Notice status_notice_ = Notice::none;
    std::optional<double> match_cancellation_until_;
#ifndef NDEBUG
#endif
    std::optional<PlayerState> local_;
    RoundSnapshot mode_;
    bool have_round_snapshot_{};
    RoundHud round_hud_;
    RoundNotifications notifications_;
    MatchDetailsHud match_details_hud_;
    PopulationSnapshot population_;
    std::optional<std::size_t> display_level_;
    std::map<PlayerId, double> caught_at_;
    std::uint32_t visual_round_{};
    bool show_hunter_shock_ = true;
    bool native_models_ = true;
    bool before_draw_enabled_{};
    std::optional<MatchPrompt> match_prompt_;
    std::string searching_mode_;
    bool post_match_overlay_{};
    std::optional<std::pair<std::uint64_t, std::uint64_t>> before_drawn_frame_;
    std::pair<std::uint64_t, std::uint32_t> drawn_scene_round_{};
    bool native_drawn_ = false;
    std::uint64_t compact_pose_submissions_{}, full_pose_submissions_{}, pose_submission_bytes_{};
    std::uint64_t pose_payload_bytes_{}, packed_pose_submissions_{}, pause_snapshot_fallbacks_{};
    std::array<std::uint64_t, max_datagram_size + 1> pose_sizes_{};
    std::optional<Pose> last_captured_pose_;
    bool trace_relay_packets_ = GetEnvironmentVariableW(L"VECTOR_DEBUG_RELAY_PACKETS", nullptr, 0) != 0;
    std::string last_relay_packet_;
    bool native_projectiles_ = false;
    bool player_opacity_reported_ = false;
    PlayerOpacity player_opacity_;
    std::uint64_t generation_{};
    std::uint64_t observed_scene_generation_{};
    std::uint64_t last_frame_{};
    std::uint32_t mesh_revision_{};
    std::unique_ptr<vmod_scene_mesh> mesh_scratch_;
    std::uint32_t epoch_{};
    std::uint32_t sequence_{};
    ServerClock server_clock_;
    std::optional<LocalTime> ping_sent_;
    std::uint32_t ping_token_{};
    double rtt_{};
    double next_ping_{};
    MotionSchedule pose_schedule_;
    double next_series_sample_{};
    std::uint64_t series_frame_{};
    std::uint32_t series_round_{};
    std::uint32_t series_epoch_{};
    Json pending_series_awards_ = Json::array();
    SimulationClock simulation_clock_;
    SimulationClock replay_clock_;
    std::vector<NativePoints> native_points_;
    std::vector<vmod_draw_point> points_;
    std::vector<vmod_draw_polygon> polygons_;
    std::vector<vmod_draw_label> text_;
    std::vector<vmod_draw_label_style> text_styles_;
};

}