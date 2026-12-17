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
constexpr double name_world_height = 105.;
constexpr float name_world_size = 20.f;
constexpr double marker_world_height = 131.;
constexpr std::array friendly_marker{1.f, 1.f, 1.f, 1.f};
constexpr std::array opposing_marker{1.f, .19f, .19f, 1.f};

float smooth_opacity(float progress) noexcept {
    return progress * progress * (3.f - 2.f * progress);
}

std::array<float, 3> chevron_opacities(double now) noexcept {
    constexpr double period = .9;
    const auto cycles = now / period;
    auto phase = static_cast<float>(cycles - std::floor(cycles));
    std::array<float, 3> result{};
    for (auto& opacity : result) {
        const auto wave = 1.f - std::abs(2.f * phase - 1.f);
        opacity = .35f + .65f * smooth_opacity(wave);
        phase -= .25f;
        if (phase < 0.f) phase += 1.f;
    }
    return result;
}

void copy_label_text(std::string_view text, std::span<char> target) {
    auto count = std::min(text.size(), target.size() - 1);
    while (count < text.size() && (static_cast<unsigned char>(text[count]) & 0xc0) == 0x80) --count;
    std::ranges::copy(text.substr(0, count), target.begin());
    target[count] = '\0';
}

std::array<vmod_draw_point, 18> capsule(Point a, Point b, double radius, double start, double end) noexcept {
    std::array<vmod_draw_point, 18> result{};
    const auto angle = std::atan2(b[1] - a[1], b[0] - a[0]);
    const auto x = std::cos(angle), y = std::sin(angle);
    const std::array centers{Point{a[0]+x*start, a[1]+y*start}, Point{b[0]-x*end, b[1]-y*end}};
    for (std::size_t side = 0; side < centers.size(); ++side) {
        const auto offset = side ? -.5 : .5;
        for (std::size_t point = 0; point <= 8; ++point) {
            const auto theta = angle + std::numbers::pi * (offset + static_cast<double>(point) / 8.);
            result[side * 9 + point] = {static_cast<float>(centers[side][0] + radius * std::cos(theta)),
                                        static_cast<float>(centers[side][1] + radius * std::sin(theta))};
        }
    }
    return result;
}

std::pair<float, float> project(const vmod_scene_frame& scene, Point point) noexcept {
    const auto& matrix = scene.transform;
    const auto y = scene.design[1] - point[1];
    return {static_cast<float>(matrix[0]*point[0] + matrix[2]*y + matrix[4]),
            static_cast<float>(matrix[1]*point[0] + matrix[3]*y + matrix[5])};
}

struct EdgeMarker {
    float x, y, vx, vy;
};

std::optional<EdgeMarker> edge_marker(const vmod_scene_frame& frame, float x, float y, float scale) {
    const auto cx = frame.design[0] / 2.f, cy = frame.design[1] / 2.f;
    const auto dx = x - cx, dy = y - cy;
    const auto distance = std::hypot(dx, dy);
    const auto margin = 25.f * scale;
    if (!(distance > 0) || !std::isfinite(distance) || cx <= margin || cy <= margin) return {};
    const auto reach = std::max(std::abs(dx) / (cx - margin), std::abs(dy) / (cy - margin));
    const auto sx = cx + dx / reach, sy = cy + dy / reach;
    const auto vx = dx / distance, vy = dy / distance;
    return EdgeMarker{sx, sy, vx, vy};
}

std::pair<float, float> project_above(const vmod_scene_frame& scene, Point point, double height) noexcept {
    point[1] -= height;
    return project(scene, point);
}

}

void SceneClient::polygon(std::span<const vmod_draw_point> points, std::array<float, 4> color) {
    if (polygons_.size() >= VMOD_DRAW_POLYGONS || points_.size() + points.size() > VMOD_DRAW_VERTICES) return;
    auto& polygon = polygons_.emplace_back();
    polygon.first = static_cast<std::uint32_t>(points_.size());
    polygon.count = static_cast<std::uint32_t>(points.size());
    std::ranges::copy(color, polygon.rgba);
    points_.insert(points_.end(), points.begin(), points.end());
}

void SceneClient::screen_polygon(const vmod_scene_frame& frame, std::span<const vmod_draw_point> points,
                                 std::array<float, 4> color) {
    if (match_input_.hidden()) return;
    const auto& m = frame.transform;
    const auto det = static_cast<double>(m[0]) * m[3] - static_cast<double>(m[1]) * m[2];
    if (!std::isfinite(det) || std::abs(det) < 1e-8 || points.size() > 4) return;
    std::array<vmod_draw_point, 4> world{};
    for (std::size_t i = 0; i < points.size(); ++i) {
        const auto x = static_cast<double>(points[i].x) - m[4];
        const auto y = static_cast<double>(points[i].y) - m[5];
        world[i] = {static_cast<float>((m[3] * x - m[2] * y) / det),
                    static_cast<float>(frame.design[1] - (m[0] * y - m[1] * x) / det)};
        if (!std::isfinite(world[i].x) || !std::isfinite(world[i].y)) return;
    }
    polygon(std::span(world).first(points.size()), color);
}

void SceneClient::append_pose(const Pose& pose, const Json& mesh) {
    for (const auto& primitive : mesh.at("triangles")) {
        std::array<vmod_draw_point, 3> triangle{};
        for (unsigned i = 0; i < triangle.size(); ++i) {
            const auto point = pose.vertices[primitive[i].get<std::size_t>()];
            triangle[i] = {static_cast<float>(point[0]), static_cast<float>(point[1])};
        }
        polygon(triangle);
    }
    for (const auto& primitive : mesh.at("capsules")) {
        const auto a = pose.vertices[primitive[0].get<std::size_t>()];
        const auto b = pose.vertices[primitive[1].get<std::size_t>()];
        polygon(capsule(a, b, primitive[2].get<double>(), primitive[3].get<double>(), primitive[4].get<double>()));
    }
}

void SceneClient::label(float x, float y, float size, std::string_view value) {
    label({std::string(value), x, y, size, {1, 1, 1, 1}, .5f, .5f});
}

void SceneClient::label(const HudLabel& view) {
    if (match_input_.hidden()) return;
    if (text_.size() >= VMOD_DRAW_LABELS || !std::isfinite(view.x) || !std::isfinite(view.y) || view.text.empty()) return;
    vmod_draw_label label{};
    copy_label_text(view.text, label.text);
    label.position = {view.x, view.y};
    label.font_size = std::clamp(view.size, 6.f, 120.f);
    text_.push_back(label);
    vmod_draw_label_style style{{view.color[0], view.color[1], view.color[2], view.color[3]},
        {view.anchor_x, view.anchor_y}, view.width, view.outline, view.raster, {}};
    if (view.text.size() >= sizeof(label.text)) copy_label_text(view.text, style.extended_text);
    text_styles_.push_back(style);
}

void SceneClient::draw(const vmod_scene_frame& frame, const vmod_scene_actor& actor, std::string_view level, double now,
                       std::optional<MatchPrompt> match, std::string_view searching, bool post_match) {
    const auto scale = hud_scale(frame.design[0], frame.design[1]);
    if (level.empty() || !scale) {
        drawn_scene_round_ = {};
        if (level.empty()) spectator_.reset();
        clear_electricity();
        clear_native();
        clear_projectiles();
        api_.draw_scene(api_.context, nullptr);
        return;
    }
    points_.clear();
    polygons_.clear();
    text_.clear();
    text_styles_.clear();
    update_caught(now);
    const vmod::Translator translator(localization_, vmod::menu_language(api_));
    if (post_match && activity_scope_ > 1 && (frame.state == VMOD_SCENE_PLAYING
        || frame.state == VMOD_SCENE_DEAD || frame.state == VMOD_SCENE_FINISHED)) {
        label(frame.design[0] / 2, frame.design[1] - 72 * scale, 19.f * scale,
              waiting_caption(translator.text("Returning to match options...")));
    }
    if (activity_scope_ <= 1 && frame.state == VMOD_SCENE_PLAYING && (match || !searching.empty())) {
        const auto tr = [&](std::string_view value) { return room_caption(translator, value); };
        const auto width = frame.design[0];
        const auto height = frame.design[1];
        const auto caption = std::string(tr(match ? "Match found" : "Finding a match")) + " · " +
            std::string(tr(match ? match->mode : searching));
        label(width / 2, height - 72 * scale, 23.f * scale, caption);
        if (match) {
            const bool has_keys = api_.sample_input && vmod::supports(&api_, VMOD_CAP_INPUT);
            const auto instruction = match->pending ? "Sending your answer..."
                : match->accepted ? "Waiting for the other players"
                : has_keys ? "F6 Accept · F7 Decline" : "Open Multiplayer to answer";
            const auto remaining = std::to_string(static_cast<unsigned>(std::ceil(match->seconds_left))) + " " + tr("seconds");
            const auto detail = match->pending ? remaining + " · " + waiting_caption(tr(instruction))
                                               : tr(instruction) + " · " + remaining;
            label(width / 2, height - 103 * scale, 18.f * scale, detail);
        }
    }
    std::array<VisibleActor, max_players> visible_storage;
    std::array<std::pair<PlayerId, Point>, max_players> candidate_storage;
    std::size_t visible_count = 0;
    const auto activity = mode_.selected_mode ? name(*mode_.selected_mode) : room_mode();
    const auto base_opacity = player_opacity_.for_mode(activity);
    const bool individual_opacity = player_opacity_.fade_nearby
        && vmod::supports(&api_, VMOD_CAP_PLAYER_OPACITY);
    const bool round_on_level = mode_.level == level;
    const bool exclude_pursuers = individual_opacity && player_opacity_.exclude_pursuers
        && round_on_level && active(mode_.phase);
    const auto opacity_hunter = exclude_pursuers && mode_.hunter ? mode_.hunter->hunter : PlayerId{};
    const bool stopping = mode_.phase == Phase::stopping;
    const bool playing_scene = frame.state == VMOD_SCENE_PLAYING || frame.state == VMOD_SCENE_DEAD
        || frame.state == VMOD_SCENE_FINISHED;
    const bool spectating = playing_scene && round_on_level && mode_.shows_gameplay_hud() && game_.spectating(now);
    const bool showing_result = round_on_level && mode_.simulation_required
        && (stopping || mode_.phase == Phase::results);
    const auto scene_round = std::pair{frame.generation, mode_.round};
    const bool continuing_result = showing_result && drawn_scene_round_ == scene_round;
    const bool show_speed = round_on_level && mode_.infection && mode_.phase == Phase::running && !match_input_.hidden();
    const bool resume_fade = show_speed && drawn_scene_round_ == scene_round && chevron_time_ && now >= *chevron_time_;
    const double fade_seconds = resume_fade ? now - *chevron_time_ : 0.;
    chevron_time_ = show_speed ? std::optional(now) : std::nullopt;
    const auto update_speed = [&](ChevronFade& fade, const RoundPlayer* member) {
        if (!resume_fade || !member || !member->connected || member->life != Life::running || !member->infected()) {
            fade = {};
            return;
        }
        fade.advance(member->run_bonus.value_or(mode_.infection->speed_bonus), fade_seconds);
    };
    drawn_scene_round_ = scene_round;
    const bool keep_view = continuing_result && playing_scene && spectator_.active();
    const bool ticking = frame.state == VMOD_SCENE_PLAYING && !game_.scene_held();
    replay_clock_.advance(ticking ? std::optional(frame.elapsed_ticks) : std::nullopt, frame.seconds);
    const auto replay_time = now - replay_clock_.lag();
    PlayerId hunter{};
    HunterReplayFocus focus;
    if (ticking && frame.point_count && game_.running() && mode_.hunter && mode_.phase == Phase::running) {
        hunter = mode_.hunter->hunter;
        focus = {{frame.anchor[0], frame.anchor[1]}, mode_.hunter->catch_radius, mode_.hunter->catch_height_factor};
    }
    const bool local_hunter = hunter && hunter == player_;
    std::size_t candidate_count = 0;
    for (auto& [id, remote] : remotes_) {
        const bool was_visible = std::exchange(remote.visible_last_draw, false);
        if (remote.state.menu || remote.state.level != level || !remote.state.mesh) continue;
        const auto caught = caught_at_.find(id);
        const bool shocked = caught != caught_at_.end() && now - caught->second < 1.5;
        const auto* member = round_on_level ? mode_.participant(id) : nullptr;
        if (show_speed) update_speed(remote.chevrons, member);
        const bool keep_visible = continuing_result && was_visible && member
            && member->life != Life::left && member->life != Life::waiting;
        if (caught != caught_at_.end() && !shocked && !keep_visible) continue;
        if (member) {
            const bool presenting_survivor = (stopping || showing_result)
                && (member->life == Life::survived || (mode_.outcome == Outcome::hunter_finished && member->life == Life::caught));
            if (!member->connected || (member->life != Life::running && !shocked && !presenting_survivor && !keep_visible)) continue;
        }
        const bool hunter_pair = !shocked && (local_hunter || (hunter && hunter == id));
        std::optional<Pose> sampled;
#ifdef MULTIPLAYER_SIMULATION
        if (authoritative_simulation(mode_, id) && simulation_) {
            try { sampled = simulation_->remote_pose(id, remote.state, now, motion_.get()); }
            catch (const std::exception& error) { fail_connection(Notice::update_failed, error.what()); return; }
        } else
#endif
        sampled = remote.poses.visible(replay_time, hunter_pair ? std::optional(focus) : std::nullopt);
        if (independent_simulation(mode_, id) && remote.state.paused)
            sampled = remote.state.pause_pose ? remote.state.pause_pose : remote.last_visible;
        else if (!sampled && remote.resume_pose && now < remote.resume_until) sampled = remote.resume_pose;
        if (sampled) remote.last_visible = std::move(*sampled);
        else if (!shocked && !keep_visible) continue;
        if (!remote.last_visible) continue;
        remote.visible_last_draw = member && mode_.simulation_required;
        const auto& pose = *remote.last_visible;
        const bool exempt = exclude_pursuers && (id == opacity_hunter || (mode_.infection && member && member->infected()));
        const auto opacity = individual_opacity && frame.point_count && !exempt
            ? nearby_player_opacity(base_opacity, pose.anchor[0] - frame.anchor[0], pose.anchor[1] - frame.anchor[1])
            : base_opacity;
        visible_storage[visible_count] = {id, &remote, shocked && show_hunter_shock_, opacity};
        if ((spectating && member && member->life == Life::running) || (keep_view && id == spectator_.target()))
            candidate_storage[candidate_count++] = {id, pose.anchor};
        ++visible_count;
    }
    auto visible = std::span(visible_storage).first(visible_count);
    const auto candidates = std::span(candidate_storage).first(candidate_count);
    if (native_models_) draw_native(visible, frame.generation, base_opacity, individual_opacity);
    else clear_native();
    std::array<vmod_polygon_opacity, VMOD_REMOTE_ACTOR_LIMIT> opacity_groups{};
    uint32_t group_count = 0;
    for (const auto& visible_actor : visible) {
        if (visible_actor.native) continue;
        const auto first = static_cast<uint32_t>(polygons_.size());
        append_pose(*visible_actor.remote->last_visible, *visible_actor.remote->state.mesh);
        const auto count = static_cast<uint32_t>(polygons_.size()) - first;
        if (individual_opacity && count && visible_actor.opacity < 1.f && group_count < opacity_groups.size()) {
            opacity_groups[group_count++] = {first, count, visible_actor.opacity};
        }
    }
    const auto player_polygon_count = static_cast<uint32_t>(polygons_.size());
#ifdef MULTIPLAYER_SIMULATION
    if (simulation_ && authoritative_simulation(mode_, player_) && round_on_level) {
        for (const auto& panel : simulation_->closing_panels()) {
            const auto x = panel.x, y = panel.y, right = x + panel.width, bottom = y + panel.height;
            polygon(std::array{vmod_draw_point{x, y}, vmod_draw_point{right, y},
                vmod_draw_point{right, bottom}, vmod_draw_point{x, bottom}}, {0, 0, 0, 1});
        }
    }
#endif
    MarkerStyle markers{scale, {}};
    if (show_speed) {
        markers.shimmer = chevron_opacities(now);
        const auto* local = mode_.participant(player_);
        update_speed(local_chevrons_, local);
        if (local_chevrons_.visibility > 0. && frame.point_count && frame.state == VMOD_SCENE_PLAYING && !spectating) {
            const auto [x, y] = project_above(frame, {frame.anchor[0], frame.anchor[1]}, marker_world_height);
            draw_speed_chevrons(frame, markers, local_chevrons_, x, y + 6.f * scale, friendly_marker);
        }
    }
    for (const auto& visible_actor : visible) draw_marker(frame, visible_actor, markers);
    spectator_.tick(frame, actor, candidates, spectating || keep_view, keep_view ? MatchButtons{} : match_buttons_, now);
    const auto estimated_server_now = server_clock_.at(LocalTime{now});
    const auto server_now = estimated_server_now ? estimated_server_now->seconds : mode_.start_at.value_or(now) - countdown_seconds;
    if (round_on_level && playing_scene && estimated_server_now && mode_.hunter && !match_input_.hidden())
        draw_hunter_cooldown(frame, server_now, scale, visible);
    draw_infection_pulses(frame, now, visible);
    if (estimated_server_now) draw_electricity(frame, server_now, visible);
    else clear_electricity();
    draw_round_hud(frame, server_now, translator);
#ifdef MULTIPLAYER_SIMULATION
    if (simulation_ && frame.state == VMOD_SCENE_FINISHED && activity_scope_ <= 1 && !mode_.match) {
        if (const auto points = simulation_->free_roam_points(frame.generation))
            label(frame.design[0] / 2, frame.design[1] * .25f, 30.f * scale,
                translator.text("Points") + " " + std::to_string(points) + " (+1000)");
    }
    if (simulation_ && authoritative_simulation(mode_, player_)) {
        try { for (const auto& message : simulation_->messages(frame)) label(message); }
        catch (const std::exception& error) { fail_connection(Notice::update_failed, error.what()); return; }
    }
#endif
    if (match_buttons_.down(MatchAction::hud)) {
        const auto count = display_level_ && population_.revision ? population_.levels[*display_level_] : visible.size() + 1;
        draw_match_details(frame, static_cast<unsigned>(count), server_now, translator);
    }
    if (match_buttons_.down(MatchAction::names)) {
        const auto world_scale = std::hypot(frame.transform[2], frame.transform[3]);
        if (std::isfinite(world_scale) && world_scale > 0) {
            const auto font_size = std::max(name_world_size * world_scale, 12.f * scale);
            for (const auto& visible_actor : visible) {
                const auto& remote = *visible_actor.remote;
                const auto [x, y] = project_above(frame, remote.last_visible->anchor, name_world_height);
                label({remote.state.name, x, y, font_size, {1, 1, 1, 1}, .5f, .5f, frame.design[0] * .34f});
            }
        }
    }
    if (estimated_server_now) draw_shots(frame.generation, server_now);
    else clear_projectiles();
    if (round_on_level && playing_scene) {
        if (estimated_server_now) notifications_.announce_last_map(mode_, player_, server_now, now, translator);
        draw_hud_layout(frame, notifications_.compose(now, frame.design[0], frame.design[1]));
    }
    const vmod_scene_draw view{frame.generation, static_cast<std::uint32_t>(points_.size()),
        static_cast<std::uint32_t>(polygons_.size()), static_cast<std::uint32_t>(text_.size()), points_.data(),
        polygons_.data(), text_.data()};
    vmod_status opacity_status = VMOD_OK;
    if (group_count) {
        opacity_status = api_.draw_styled_scene_with_polygon_opacities
            ? api_.draw_styled_scene_with_polygon_opacities(api_.context, &view, text_styles_.data(), opacity_groups.data(), group_count)
            : VMOD_NOT_SUPPORTED;
    } else if (!individual_opacity && player_polygon_count && base_opacity < 1.f) {
        opacity_status = vmod::supports(&api_, VMOD_CAP_SCENE_OPACITY) && api_.draw_styled_scene_with_opacity
            ? api_.draw_styled_scene_with_opacity(api_.context, &view, text_styles_.data(), player_polygon_count, base_opacity)
            : VMOD_NOT_SUPPORTED;
    }
    const bool composite_players = group_count || (!individual_opacity && player_polygon_count && base_opacity < 1.f);
    if (composite_players && opacity_status == VMOD_OK) {
        report_player_opacity(opacity_status);
        return;
    }
    const auto status = vmod::supports(&api_, VMOD_CAP_STYLED_HUD) && api_.draw_styled_scene
        ? api_.draw_styled_scene(api_.context, &view, text_styles_.data()) : api_.draw_scene(api_.context, &view);
    if (opacity_status == VMOD_NOT_SUPPORTED && status == VMOD_OK) report_player_opacity(opacity_status);
}

std::unique_ptr<SceneClient::NativeNames> SceneClient::native_names(const std::optional<Json>& mesh) {
    if (!mesh) return {};
    const auto names = mesh->find("node_names");
    if (names == mesh->end() || !names->is_array() || names->size() > VMOD_SCENE_POINTS) return {};
    if (!std::ranges::all_of(actor_skeleton, [&](std::string_view name) {
            return std::ranges::any_of(*names, [=](const Json& candidate) { return text(candidate) == name; });
        })) return {};
    auto result = std::make_unique<NativeNames>();
    for (std::size_t i = 0; i < names->size(); ++i) {
        const auto name = text((*names)[i]);
        if (name.empty() || name.size() >= sizeof(result->names[i]) || name.find('\0') != std::string_view::npos) return {};
        std::ranges::copy(name, result->names[i]);
    }
    return result;
}

void SceneClient::clear_native() noexcept {
    if (std::exchange(native_drawn_, false)) api_.draw_remote_actors(api_.context, 0, nullptr, 0);
}

void SceneClient::draw_native(std::span<VisibleActor> visible, std::uint64_t generation,
                              float base_opacity, bool individual_opacity) {
    const bool managed_electricity = HunterPresentation::available(mode_)
        && vmod::supports(&api_, VMOD_CAP_HUNTER_EFFECTS) && api_.set_hunter_effects;
    if (!vmod::supports(&api_, VMOD_CAP_NATIVE_ACTORS) || !api_.draw_remote_actors) return;
    const bool infected_outfit = vmod::supports(&api_, VMOD_CAP_INFECTED_OUTFIT);
    const bool planar_models = vmod::supports(&api_, VMOD_CAP_NATIVE_PLANAR_ACTORS);

    native_points_.clear();
    native_points_.reserve(VMOD_REMOTE_ACTOR_LIMIT);
    std::array<vmod_remote_actor, VMOD_REMOTE_ACTOR_LIMIT> actors{};
    std::array<VisibleActor*, VMOD_REMOTE_ACTOR_LIMIT> submitted{};
    std::array<float, VMOD_REMOTE_ACTOR_LIMIT> opacities{};
    for (auto& actor : visible) {
        const auto& names = actor.remote->native_names;
        const auto& pose = *actor.remote->last_visible;
        if (!names || pose.vertices.size() > VMOD_SCENE_POINTS
            || native_points_.size() == actors.size()) continue;
        unsigned appearance = actor.remote->state.appearance;
        const auto role = mode_.presentation_role(actor.id);
        if (role == RoundRole::hunter) appearance = VMOD_MODEL_HUNTER;
        const bool infected = infected_outfit && role == RoundRole::infected;
        const bool planar = infected && planar_models && pose.depths.empty();
        if (!planar && pose.vertices.size() != pose.depths.size()) continue;
        const auto body = infected ? static_cast<unsigned>(VMOD_MODEL_INFECTED) : (appearance & 3u);
        auto layers = infected ? 0u : (appearance & ~3u);
        if (body == VMOD_MODEL_HELPER) {
            layers |= VMOD_MODEL_CAP;
            if (!(layers & VMOD_MODEL_LAYER_2)) layers |= VMOD_MODEL_SHIRT;
        } else if (body == VMOD_MODEL_GIRL) {
            layers |= VMOD_MODEL_TAIL;
        }
        const auto index = native_points_.size();
        auto& storage = native_points_.emplace_back();
        for (std::size_t i = 0; i < pose.vertices.size(); ++i) {
            storage.points[i][0] = static_cast<float>(pose.vertices[i][0]);
            storage.points[i][1] = static_cast<float>(pose.vertices[i][1]);
            if (!planar) storage.points[i][2] = pose.depths[i];
        }
        const auto flags = (actor.shocked && !managed_electricity ? static_cast<unsigned>(VMOD_REMOTE_SHOCK) : 0u)
            | (planar ? static_cast<unsigned>(VMOD_REMOTE_PLANAR_POSE) : 0u);
        actors[index] = {actor.id, 0, body, layers, flags,
            static_cast<std::uint32_t>(pose.vertices.size()), names->names, storage.points};
        submitted[index] = &actor;
        opacities[index] = actor.opacity;
    }
    const auto count = static_cast<std::uint32_t>(native_points_.size());
    if (!count) {
        clear_native();
        return;
    }
    const bool translucent = individual_opacity
        ? std::ranges::any_of(std::span(opacities).first(count), [](float opacity) { return opacity < 1.f; })
        : base_opacity < 1.f;
    if (translucent && !individual_opacity && count != visible.size()) {
        clear_native();
        return;
    }
    vmod_status status = VMOD_NOT_SUPPORTED;
    if (individual_opacity && api_.draw_remote_actors_with_opacities) {
        status = api_.draw_remote_actors_with_opacities(api_.context, generation, actors.data(), count, opacities.data());
        if (status != VMOD_OK && translucent) {
            clear_native();
            return;
        }
    } else if (translucent && vmod::supports(&api_, VMOD_CAP_SCENE_OPACITY) && api_.draw_remote_actors_with_opacity) {
        status = api_.draw_remote_actors_with_opacity(api_.context, generation, actors.data(), count, base_opacity);
    }
    const auto opacity_status = status;
    if (status != VMOD_OK) status = api_.draw_remote_actors(api_.context, generation, actors.data(), count);
    if (status != VMOD_OK) {
        clear_native();
        return;
    }
    if (translucent) report_player_opacity(opacity_status);
    native_drawn_ = true;
    for (auto* actor : std::span(submitted).first(count)) actor->native = true;
}

void SceneClient::report_player_opacity(vmod_status status) noexcept {
    if (status == VMOD_OK) {
        player_opacity_reported_ = false;
        return;
    }
    if (status != VMOD_NOT_SUPPORTED || std::exchange(player_opacity_reported_, true) || !api_.log) return;
    api_.log(api_.context, vmod::view("Player opacity is unavailable in the current renderer; "
                                      "players are drawn opaque."));
}

void SceneClient::update_caught(double now) {
    if (!active(mode_.phase) || !mode_.hunter) {
        caught_at_.clear();
        visual_round_ = 0;
        return;
    }
    if (mode_.round != visual_round_) {
        caught_at_.clear();
        visual_round_ = mode_.round;
    }
    for (const auto& [id, remote] : remotes_) {
        const auto* player = mode_.participant(id);
        if (player && player->life == Life::caught) {
            const auto stamp = player->caught_at;
            const auto offset = server_clock_.offset();
            caught_at_.try_emplace(id, stamp && offset ? offset->to_local(ServerTime{*stamp}).seconds : now);
        }
    }
}

void SceneClient::draw_round_hud(const vmod_scene_frame& frame, double server_now, const vmod::Translator& translator) {
    std::string_view target_name;
    if (const auto target = remotes_.find(spectator_.target()); target != remotes_.end()) {
        target_name = target->second.state.name;
    }
    const auto& hud = round_hud_.compose(mode_, player_, server_now, frame.design[0], frame.design[1],
        spectator_.hud_text(target_name, translator, match_input_, match_buttons_.down(MatchAction::hud)), translator);
    draw_hud_layout(frame, hud);
}

void SceneClient::draw_hud_layout(const vmod_scene_frame& frame, const HudLayout& hud) {
    for (const auto& text : hud.labels) label(text);
    for (const auto& shape : hud.rectangles) {
        const auto top = frame.design[1] - shape.top;
        const auto bottom = frame.design[1] - shape.bottom;
        const std::array points{vmod_draw_point{shape.left, bottom}, vmod_draw_point{shape.right, bottom},
                                vmod_draw_point{shape.right, top}, vmod_draw_point{shape.left, top}};
        screen_polygon(frame, points, shape.color);
    }
}

void SceneClient::draw_match_details(const vmod_scene_frame& frame, unsigned count, double server_now,
                                     const vmod::Translator& translator) {
    std::array<MatchDetailsPlayer, max_players> roster{};
    std::size_t roster_size{};
    if (!mode_.match || !mode_.match->series) {
        roster[roster_size++] = {player_, nickname_};
        for (const auto& [id, remote] : remotes_) {
            if (roster_size == roster.size()) break;
            roster[roster_size++] = {id, remote.state.name};
        }
    }
    const auto ping = static_cast<unsigned>(std::clamp(rtt_, 0., 10.) * 1000.);
    const MatchDetailsView view{frame.design[0], frame.design[1], server_now, player_, count, ping,
                                std::span(roster).first(roster_size)};
    draw_hud_layout(frame, match_details_hud_.compose(mode_, view, translator));
}

void SceneClient::ChevronFade::advance(double bonus, double seconds) noexcept {
    constexpr double fade_in_seconds = .16;
    constexpr double fade_out_seconds = .32;
    constexpr double maximum_bonus = .2;
    if (!std::isfinite(bonus) || bonus == 0.) {
        visibility = std::max(0., visibility - seconds / fade_out_seconds);
        return;
    }
    const bool reverse = bonus < 0.;
    const double target = bonus >= maximum_bonus ? 1. : 0.;
    const auto step = seconds / fade_in_seconds;
    if (visibility == 0. || reverse != reversed) third = target;
    else third += std::clamp(target - third, -step, step);
    reversed = reverse;
    visibility = std::min(1., visibility + step);
}

void SceneClient::draw_speed_chevrons(const vmod_scene_frame& frame, const MarkerStyle& style,
                                       const ChevronFade& fade, float x, float y, std::array<float, 4> tint) {
    if (fade.visibility <= 0.) return;
    const bool white = tint == friendly_marker;
    const auto opacity = smooth_opacity(static_cast<float>(fade.visibility));
    const auto third = smooth_opacity(static_cast<float>(fade.third));
    const unsigned count = third > 0.f ? 3 : 2;
    if (polygons_.size() + count * 2 > VMOD_DRAW_POLYGONS || points_.size() + count * 8 > VMOD_DRAW_VERTICES) return;
    const auto scale = style.scale;
    const auto direction = fade.reversed ? -scale : scale;
    const auto first = x - 4.5f * (1.f + third) * direction;
    const auto last = first + 9.f * (count - 1) * direction;
    if (std::min(first, last) < 4.f * scale || std::max(first, last) > frame.design[0] - 4.f * scale
        || y < 6.f * scale || y > frame.design[1] - 6.f * scale) return;
    for (unsigned i = 0; i < count; ++i) {
        const auto center = first + 9.f * i * direction;
        const vmod_draw_point tip{center + 4.f * direction, y};
        const vmod_draw_point notch{center + direction, y};
        const auto outer = center - 4.f * direction;
        const auto inner = center - direction;
        const auto top = y + 6.f * scale, bottom = y - 6.f * scale;
        const auto alpha = (*style.shimmer)[i] * opacity * (i == 2 ? third : 1.f);
        if (white) tint.fill(alpha);
        else tint[3] = alpha;
        screen_polygon(frame, std::array{tip, vmod_draw_point{inner, top}, vmod_draw_point{outer, top}, notch}, tint);
        screen_polygon(frame, std::array{notch, vmod_draw_point{outer, bottom}, vmod_draw_point{inner, bottom}, tip}, tint);
    }
}

void SceneClient::draw_marker(const vmod_scene_frame& frame, const VisibleActor& remote, const MarkerStyle& style) {
    const auto scale = style.scale;
    if (mode_.mode == Mode::free_roam) {
        if (!remote.remote->state.paused) return;
        const auto [center_x, center_y] = project_above(frame, remote.remote->last_visible->anchor, marker_world_height);
        for (const auto offset : {-6.f, 2.f}) {
            const auto left = center_x + offset * scale;
            const auto right = left + 4.f * scale;
            const auto bottom = center_y - 7.f * scale;
            const auto top = center_y + 7.f * scale;
            const std::array bar{vmod_draw_point{left, bottom}, vmod_draw_point{right, bottom},
                                 vmod_draw_point{right, top}, vmod_draw_point{left, top}};
            screen_polygon(frame, bar, {1.f, 1.f, 1.f, 1.f});
        }
        return;
    }
    if (mode_.phase != Phase::running || !uses_contact(mode_.mode)) return;
    const auto* player = mode_.participant(remote.id);
    const auto* local = mode_.participant(player_);
    if (!player || !local || player->life != Life::running || local->life != Life::running) return;
    const bool remote_pursuer = mode_.infection ? player->infected() : mode_.hunter->hunter == remote.id;
    const bool marker = mode_.infection ? (local->infected() || remote_pursuer) : mode_.hunter->hunter == player_;
    if (!marker && !remote_pursuer) return;
    const auto [x, y] = project(frame, remote.remote->last_visible->anchor);
    const auto tint = mode_.infection && local->infected() && remote_pursuer ? friendly_marker : opposing_marker;
    if (x >= 0 && y >= 0 && x <= frame.design[0] && y <= frame.design[1]) {
        if (marker) {
            const auto [arrow_x, arrow_y] = project_above(frame, remote.remote->last_visible->anchor, marker_world_height);
            const auto arrow = std::array{vmod_draw_point{arrow_x, arrow_y},
                vmod_draw_point{arrow_x - 6.f * scale, arrow_y + 7.f * scale},
                vmod_draw_point{arrow_x + 6.f * scale, arrow_y + 7.f * scale}};
            screen_polygon(frame, arrow, tint);
            if (mode_.infection && remote_pursuer && style.shimmer)
                draw_speed_chevrons(frame, style, remote.remote->chevrons, arrow_x, arrow_y + 16.f * scale, tint);
        }
        return;
    }
    const auto edge = edge_marker(frame, x, y, scale);
    if (!edge) return;
    const auto [sx, sy, vx, vy] = *edge;
    const auto arrow = std::array{vmod_draw_point{sx, sy},
        vmod_draw_point{sx - (17.f * vx + 6.f * vy) * scale, sy - (17.f * vy - 6.f * vx) * scale},
        vmod_draw_point{sx - (17.f * vx - 6.f * vy) * scale, sy - (17.f * vy + 6.f * vx) * scale}};
    screen_polygon(frame, arrow, tint);
    if (remote_pursuer) label(sx - 10.f * vx * scale, sy - 10.f * vy * scale, 14.f * scale, mode_.infection ? "I" : "H");
}

void SceneClient::draw_hunter_cooldown(const vmod_scene_frame& frame, double server_now, float scale,
                                       std::span<const VisibleActor> visible) {
    const auto dial = HunterCooldown::sample(mode_, server_now);
    if (!dial || polygons_.size() + HunterCooldown::max_polygons > VMOD_DRAW_POLYGONS
        || points_.size() + HunterCooldown::max_vertices > VMOD_DRAW_VERTICES) return;
    const auto hunter = mode_.hunter->hunter;
    Point anchor{frame.anchor[0], frame.anchor[1]};
    if (hunter != player_) {
        const auto actor = std::ranges::find(visible, hunter, &VisibleActor::id);
        if (actor == visible.end()) return;
        anchor = actor->remote->last_visible->anchor;
    } else if (!frame.point_count || frame.state != VMOD_SCENE_PLAYING) return;

    const auto [x, y] = project(frame, anchor);
    vmod_draw_point center{};
    if (x >= 0.f && x <= frame.design[0] && y >= 0.f && y <= frame.design[1]) {
        const auto [head_x, head_y] = project_above(frame, anchor, marker_world_height);
        const auto margin = (HunterCooldown::radius + 2.f) * scale;
        center = {std::clamp(head_x, margin, frame.design[0] - margin),
                  std::clamp(head_y + HunterCooldown::radius * scale, margin, frame.design[1] - margin)};
    } else {
        const auto edge = edge_marker(frame, x, y, scale);
        if (!edge) return;
        center = {edge->x - 32.f * scale * edge->vx, edge->y - 32.f * scale * edge->vy};
    }
    dial->draw(center, scale, [&](const auto& vertices, HudColor color) { screen_polygon(frame, vertices, color); });
}

void SceneClient::draw_infection_pulses(const vmod_scene_frame& frame, double now,
                                        std::span<const VisibleActor> visible) {
    const auto draw_pulse = [&](PlayerId id, Point center, const char (*names)[65], std::size_t count,
                                const auto& point_at) {
        const auto age = infection_pulses_.age(id, now);
        if (!age) return;

        if (names) {
            for (std::size_t index = 0; index < count; ++index) {
                if (bounded_text(names[index], 65) == "NChest") {
                    center = point_at(index);
                    break;
                }
            }
        }
        const auto [x, y] = project(frame, center);
        if (!std::isfinite(x) || !std::isfinite(y) || x < 0 || y < 0 || x > frame.design[0] || y > frame.design[1]) return;

        const auto progress = static_cast<float>(*age / InfectionPulses::duration_seconds);
        const auto fade = 1.f - progress * progress * (3.f - 2.f * progress);
        const auto point = [&](float dx, float dy) {
            return vmod_draw_point{static_cast<float>(center[0] + dx), static_cast<float>(center[1] - dy)};
        };
        const auto slash = std::array{point(-64, -34), point(63, 41), point(48, 65), point(-73, -12)};
        const auto highlight = std::array{point(-63, -21), point(56, 47), point(53, 54), point(-66, -15)};
        const auto drift = 38.f * progress;
        const auto upper_streak = std::array{point(-65 - drift, 17), point(-24 - drift, 39), point(-29 - drift, 48)};
        const auto lower_streak = std::array{point(-82 - drift, -35), point(-39 - drift, -19), point(-46 - drift, -13)};
        polygon(slash, {.58f, .035f, .13f, .78f * fade});
        polygon(highlight, {1.f, .26f, .33f, .72f * fade});
        polygon(upper_streak, {.86f, .08f, .20f, .75f * fade});
        polygon(lower_streak, {.77f, .06f, .17f, .65f * fade});
    };

    if (frame.point_count && frame.point_count <= VMOD_SCENE_POINTS) {
        const auto names = mesh_scratch_ && mesh_scratch_->revision == frame.mesh_revision ? mesh_scratch_->names : nullptr;
        draw_pulse(player_, {frame.anchor[0], frame.anchor[1]}, names, frame.point_count, [&](std::size_t index) {
            return Point{frame.points[index][0], frame.points[index][1]};
        });
    }
    for (const auto& actor : visible) {
        const auto& pose = *actor.remote->last_visible;
        const auto names = actor.remote->native_names && pose.epoch == actor.remote->state.epoch
            ? actor.remote->native_names->names : nullptr;
        draw_pulse(actor.id, pose.anchor, names, pose.vertices.size(), [&](std::size_t index) { return pose.vertices[index]; });
    }
}

void SceneClient::clear_electricity() noexcept {
    if (std::exchange(electricity_owned_, false) && vmod::supports(&api_, VMOD_CAP_HUNTER_EFFECTS)
        && api_.set_hunter_effects) api_.set_hunter_effects(api_.context, 0, 0, nullptr, 0);
}

void SceneClient::draw_electricity(const vmod_scene_frame& frame, double server_now, std::span<const VisibleActor> visible) {
    if (!vmod::supports(&api_, VMOD_CAP_HUNTER_EFFECTS) || !api_.set_hunter_effects) return;
#ifdef MULTIPLAYER_SIMULATION
    if (simulation_ && authoritative_simulation(mode_, player_) && !mode_.hunter && !mode_.infection) {
        try {
            const auto effects = simulation_->electricity(show_hunter_shock_);
            if (!effects.scope || effects.effects.empty()) { clear_electricity(); return; }
            const auto status = api_.set_hunter_effects(api_.context, frame.generation, effects.scope,
                effects.effects.data(), static_cast<uint32_t>(effects.effects.size()));
            if (status != VMOD_OK && status != VMOD_NOT_FOUND) throw std::runtime_error("Vector could not render authoritative NPC electricity");
            if (status == VMOD_OK) electricity_owned_ = true;
        } catch (const std::exception& error) { fail_connection(Notice::update_failed, error.what()); }
        return;
    }
#endif
    if (!HunterPresentation::available(mode_) || !active(mode_.phase)) {
        clear_electricity();
        return;
    }
    constexpr std::array body_bones{"NNeck", "NPivot", "NKnee_1", "NKnee_2", "NElbow_1", "NElbow_2"};
    constexpr std::array hand_bones{"NKnuckles_1", "NKnuckles_2"};
    const auto events = presentation_.frame(mode_, server_now);
    std::uint32_t count = 0;
    for (const auto& event : events) {
        if (!show_hunter_shock_ && !event.charge) continue;
        const auto presented = [&](PlayerId id) {
            return id == player_ || std::ranges::any_of(visible, [id](const auto& actor) { return actor.id == id; });
        };
        if (!presented(event.actor)) {
            if (event.charge) continue;
            const auto* member = mode_.participant(event.actor);
            if (!member || !member->connected || (member->life != Life::dead && member->life != Life::finished
                && member->life != Life::survived)) continue;
        }
        if (event.charge) {
            const auto& charge = *mode_.hunter->hand_charge;
            if (!charge.shooting && (!charge.target || !presented(charge.target))) continue;
        }
        const char (*names)[65] = nullptr;
        const Pose* remote_pose = nullptr;
        std::uint32_t points = 0, epoch = 0;
        if (event.actor == player_ && local_ && mesh_scratch_ && mesh_scratch_->revision == frame.mesh_revision) {
            names = mesh_scratch_->names;
            points = frame.point_count;
            epoch = local_->epoch;
        } else {
            const auto remote = remotes_.find(event.actor);
            if (remote == remotes_.end() || remote->second.state.level != mode_.level
                || !remote->second.native_names || !remote->second.last_visible) continue;
            names = remote->second.native_names->names;
            remote_pose = &*remote->second.last_visible;
            points = static_cast<std::uint32_t>(remote_pose->vertices.size());
            epoch = remote->second.state.epoch;
            if (remote_pose->epoch != epoch) continue;
        }
        if (!names || !epoch || !points || points > VMOD_SCENE_POINTS) continue;
        auto& effect = electric_scratch_[count];
        effect = {};
        effect.actor = event.actor;
        effect.epoch = epoch;
        effect.event = event.serial;
        effect.kind = event.charge ? VMOD_HUNTER_CHARGE : VMOD_HUNTER_CATCH;
        effect.age = static_cast<float>(event.age);
        effect.flags = event.sound ? VMOD_HUNTER_EFFECT_SOUND : 0;
        effect.origin[0] = remote_pose ? static_cast<float>(remote_pose->anchor[0]) : frame.anchor[0];
        effect.origin[1] = remote_pose ? static_cast<float>(remote_pose->anchor[1]) : frame.anchor[1];
        const auto bones = event.charge ? std::span<const char* const>(hand_bones) : std::span<const char* const>(body_bones);
        bool complete = true;
        for (std::size_t index = 0; index < bones.size(); ++index) {
            std::uint32_t point = 0;
            while (point < points && bounded_text(names[point], 65) != bones[index]) ++point;
            if (point == points) { complete = false; break; }
            for (std::size_t axis = 0; axis < 2; ++axis) effect.points[index][axis] = remote_pose
                ? static_cast<float>(remote_pose->vertices[point][axis]) : frame.points[point][axis];
        }
        if (complete) ++count;
    }
    if (!presentation_.scope()) return;
    const auto result = api_.set_hunter_effects(api_.context, frame.generation, presentation_.scope(),
                                               electric_scratch_.data(), count);
    if (result == VMOD_OK) electricity_owned_ = true;
    else {
        clear_electricity();
        const auto diagnostic = "Native Hunter presentation is unavailable (" + std::to_string(result) + ").";
        if (status_ != diagnostic) set_status(Notice::hunter_presentation_failed, diagnostic);
    }
}

void SceneClient::clear_projectiles() noexcept {
    if (std::exchange(native_projectiles_, false)) {
        api_.draw_hunter_projectiles(api_.context, 0, nullptr, 0);
    }
}

void SceneClient::draw_shots(std::uint64_t generation, double now) {
    const auto shots = mode_.hunter && mode_.hunter->abilities
        ? std::span<const HunterShot>(mode_.hunter->abilities->shots) : std::span<const HunterShot>{};
    std::array<vmod_hunter_projectile, VMOD_HUNTER_PROJECTILE_LIMIT> effects{};
    std::array<float, VMOD_HUNTER_PROJECTILE_LIMIT> directions{};
    std::uint32_t count = 0;
    for (const auto& shot : shots) {
        if (now < shot.stamp || now >= shot.end) continue;
        constexpr auto projectile_duration = 2400. / 1800.;
        const auto age = std::min(now - shot.stamp, projectile_duration);
        const auto px = static_cast<float>(shot.origin[0] + shot.direction * 1800. * age);
        const auto frame = static_cast<std::uint32_t>(age * 60.) % VMOD_HUNTER_PROJECTILE_FRAMES;
        effects[count] = {px, static_cast<float>(shot.origin[1]), frame};
        directions[count++] = static_cast<float>(shot.direction);
    }
    if ((count || native_projectiles_) && vmod::supports(&api_, VMOD_CAP_HUNTER_PROJECTILES)
        && api_.draw_hunter_projectiles) {
        if (api_.draw_hunter_projectiles(api_.context, generation, effects.data(), count) == VMOD_OK) {
            native_projectiles_ = native_projectiles_ || count != 0;
            return;
        }
        clear_projectiles();
    }
    for (std::uint32_t index = 0; index < count; ++index) {
        const auto& shot = effects[index];
        const auto tail = shot.x - directions[index] * 36.f;
        const std::array vertices{vmod_draw_point{shot.x, shot.y}, vmod_draw_point{tail, shot.y - 6},
                                  vmod_draw_point{tail, shot.y + 6}};
        polygon(vertices, {.34f, .77f, 1.f, 1.f});
    }
}

}