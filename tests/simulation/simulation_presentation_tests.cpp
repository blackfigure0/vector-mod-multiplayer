#include "gameplay/modes.hpp"
#include "presentation/simulation_presentation.hpp"
#include "../test.hpp"
#include "protocol/protocol.hpp"
#include <cstring>
#include <iostream>

using namespace multiplayer;
using namespace multiplayer::simulation;

namespace {

struct Host {
    SimulationContent content;
    vmod_api api{};
    std::vector<vmod_simulation_runner_pose> projected;
    std::vector<vmod_simulation_effect> effects;
    unsigned frames{}, releases{};
    uint32_t elapsed{}, confirmed_elapsed{}, confirmed_state{}, confirmed_delay{};
    bool wrong_layout{}, release_failed{};
    bool actor_visible{};
    bool primitive_entity{};
    uint32_t primitive_runner{};
    std::vector<std::size_t> runner_order;
    std::vector<std::string> native_actor_names;
    std::vector<std::string> native_primitive_names;
    std::vector<uint32_t> model_sizes;
    std::vector<float> model_last_x;

    Host() {
        for (const auto& name : {"NPivot", "COM", "DetectorH", "DetectorV", "Camera", "NToe_1", "NToe_2", "NHeel_1", "NHeel_2"}) {
            NodeDefinition node; node.name = name; node.mass = 1; content.assets.skeleton.nodes.push_back(node);
        }
        MoveDefinition idle; idle.name = "idle"; idle.file_name = "idle.bin"; idle.pivot_node = "NPivot";
        content.assets.moves.emplace(idle.name, idle); content.assets.rules.moves.emplace("idle", MoveRules{});
        content.assets.clips.emplace(idle.file_name, AnimationClip{{AnimationFrame(9), AnimationFrame(9), AnimationFrame(9)}});
        content.assets.render_parts.emplace("1.xml", SkeletonPart{}); content.assets.render_parts.emplace("GEAR_CAP.xml", SkeletonPart{});
        LevelAssets level; level.level = "DOWNTOWN_STORY_02";
        level.objects.push_back({0, {}, "test", {}, {}});
        level.models.push_back({"Model", {{"Name", "Player"}, {"Type", "1"}, {"AI", "0"}, {"BirthSpawn", "DefaultSpawn"}}, {}});
        LevelRunnerDefinition spawn; spawn.name = "DefaultSpawn"; spawn.kind = RunnerKind::spawn;
        spawn.authored = {"Spawn", {{"Animation", "idle|0"}}, {}};
        level.runners.push_back(spawn);
        LevelRunnerDefinition image; image.id = 1; image.kind = RunnerKind::image; image.name = "door"; level.runners.push_back(image);
        LevelRunnerDefinition item; item.id = 2; item.kind = RunnerKind::item; item.position = {30, 40, 0}; level.runners.push_back(item);
        LevelRunnerDefinition animation; animation.id = 3; animation.kind = RunnerKind::animation; level.runners.push_back(animation);
        content.levels.emplace(level.level, std::move(level));
        api.abi_version = VMOD_ABI_VERSION; api.size = sizeof(api); api.context = this;
        api.capabilities = VMOD_CAP_SIMULATED_SCENE | VMOD_CAP_SIMULATED_RUNNERS | VMOD_CAP_SIMULATED_RESULT | VMOD_CAP_SIMULATED_EFFECTS | VMOD_CAP_SIMULATED_MODEL_RUNNERS | VMOD_CAP_SIMULATED_ACTOR_STATE | VMOD_CAP_SIMULATED_MODEL_POINTS | VMOD_CAP_PREDICTED_ITEM_EFFECTS;
        api.get_simulation_model = [](void* context, uint64_t generation, uint32_t index, vmod_simulation_model* output,
                                      vmod_simulation_point* points, uint32_t capacity) -> vmod_status {
            const auto& host = *static_cast<Host*>(context);
            if (index > 1 || (index && !host.primitive_entity)) return VMOD_NOT_FOUND;
            const auto& skeleton = host.content.assets.skeleton;
            *output = {}; output->generation = generation; output->id = index + 1;
            output->kind = index ? VMOD_SIMULATION_ANIMATED_PRIMITIVE : VMOD_SIMULATION_HUMAN;
            if (!index) std::memcpy(output->name, "Player", 7);
            const auto& names = index ? host.native_primitive_names : host.native_actor_names;
            output->point_count = static_cast<uint32_t>(names.empty() ? skeleton.nodes.size() : names.size());
            if (!capacity) return VMOD_OK;
            if (capacity < output->point_count) return VMOD_LIMIT;
            for (uint32_t node = 0; node < output->point_count; ++node) {
                points[node] = {};
                std::strcpy(points[node].name, (names.empty() ? skeleton.nodes[node].name : names[node]).c_str());
            }
            if (index) points[0].position[0] = 9000;
            return VMOD_OK;
        };
        api.get_simulation_model_runner = [](void* context, uint64_t, uint32_t entity, uint32_t* runner) -> vmod_status {
            const auto& host = *static_cast<Host*>(context);
            if (entity != 2 || !host.primitive_entity || !host.primitive_runner) return VMOD_NOT_FOUND;
            *runner = host.primitive_runner; return VMOD_OK;
        };
        api.get_simulation_runner = [](void* context, uint64_t generation, uint32_t index, vmod_simulation_runner* output) -> vmod_status {
            const auto& host = *static_cast<Host*>(context);
            const auto& level = host.content.levels.begin()->second;
            if (index >= level.runners.size()) return VMOD_NOT_FOUND;
            const auto& runner = level.runners[host.runner_order.empty() ? index : host.runner_order.at(index)];
            *output = {generation, index + 1, static_cast<uint32_t>(runner.kind) + 1,
                {runner.position.x + (host.wrong_layout && index == 1 ? 1000. : 0.), runner.position.y}};
            return VMOD_OK;
        };
        api.set_simulation_scene = [](void* context, const vmod_simulation_scene* frame) -> vmod_status {
            auto& host = *static_cast<Host*>(context);
            if (!frame) {
                ++host.releases;
                return host.release_failed ? VMOD_NOT_FOUND : VMOD_OK;
            }
            CHECK(frame->size == sizeof(*frame)); ++host.frames;
            CHECK(frame->actor_state_present == 1 && (frame->actor.direction == -1 || frame->actor.direction == 1));
            host.elapsed = frame->elapsed_ticks; host.confirmed_elapsed = frame->confirmed_ticks;
            host.confirmed_state = frame->confirmed_state; host.confirmed_delay = frame->confirmed_outcome_delay;
            host.projected.assign(frame->runners, frame->runners + frame->runner_count);
            host.model_sizes.clear(); host.model_last_x.clear();
            for (uint32_t index = 0; index < frame->model_count; ++index) {
                const auto& model = frame->models[index];
                if (!index) host.actor_visible = model.visible != 0;
                host.model_sizes.push_back(model.point_count);
                host.model_last_x.push_back(model.points[model.point_count - 1][0]);
            }
            std::set<uint64_t> effect_sequences;
            for (const auto& effect : std::span(frame->effects, frame->effect_count))
                CHECK(effect.sequence && effect_sequences.insert(effect.sequence).second);
            host.effects.assign(frame->effects, frame->effects + frame->effect_count); return VMOD_OK;
        };
    }
};

void projections_interpolate_objects_and_separate_predicted_pickups_from_confirmed_rewards() {
    Host host;
    SimulationWorld world(host.content.assets, host.content.levels.begin()->second);
    SimulationPresentation presentation(host.api, host.content);
    vmod_scene_frame frame{}; frame.generation = 1; frame.sequence = 1; frame.mesh_revision = 1;
    std::memcpy(frame.level, "DOWNTOWN_STORY_02.xml", 21);
    presentation.bind(frame, world, VMOD_MODEL_RUNNER, 0);
    auto predicted = world.state();
    predicted.runners[1].position.x = 100; predicted.runners[1].color = {.25f, .5f, .75f, 1};
    predicted.runners[2].active = false; predicted.actors[0].collected_items.insert(2);
    presentation.advance(predicted);
    CHECK(presentation.present(1, predicted, .5f, 1, &world.state()) == VMOD_OK);
    CHECK(host.projected.size() == 4 && host.projected[1].position[0] == 50 && host.projected[1].color[1] == .5f);
    CHECK(!(host.projected[2].flags & (VMOD_SIMULATION_RUNNER_VISIBLE | VMOD_SIMULATION_ITEM_CONFIRMED)));
    CHECK(host.projected[2].flags & VMOD_SIMULATION_ITEM_PREDICTED);
    CHECK(presentation.present(2, predicted, 1, 1.016, &predicted) == VMOD_OK);
    CHECK(host.projected[2].flags & VMOD_SIMULATION_ITEM_CONFIRMED);
    predicted.presentation_sequence = 1; predicted.runners[3].effect_sequence = 1;
    CHECK(presentation.present(3, predicted, 1, 1.02, &world.state()) == VMOD_OK && host.effects.size() == 1);
    const auto predicted_effect = host.effects[0].sequence;
    predicted.tick = 120; predicted.control.paused_ticks = 40;
    auto confirmed = predicted; confirmed.tick = 100; confirmed.control.paused_ticks = 30;
    confirmed.outcome = WorldOutcome::won; confirmed.outcome_delay = 5;
    confirmed.runners[3].effect_tick = 20;
    confirmed.presentation_sequence = 2;
    confirmed.presentation.push_back({2, 65, {95, WorldNoticeKind::sound, {}, {}, "step1|step2"}});
    CHECK(presentation.present(3, predicted, 1, 1.02, &confirmed) == VMOD_OK);
    CHECK(host.elapsed == 80 && host.confirmed_elapsed == 70 && host.confirmed_state == VMOD_SCENE_FINISHED && host.confirmed_delay == 5);
    CHECK(host.effects.size() == 2 && host.effects[0].runner == 4 && host.effects[0].age_ticks == 0);
    CHECK(host.effects[1].runner == 0 && host.effects[0].sequence == predicted_effect && host.effects[1].age_ticks == 0 && std::strcmp(host.effects[1].sound, "step1.wav") == 0);
    world.restore(predicted); ++frame.mesh_revision;
    presentation.bind(frame, world, VMOD_MODEL_RUNNER, VMOD_MODEL_CAP);
    CHECK(host.releases == 0);
    CHECK(presentation.present(3, predicted, 1, 1.032, &predicted) == VMOD_OK && host.projected[1].position[0] == 100);
    const auto rendered = host.frames;
    host.wrong_layout = true;
    bool rejected{};
    try { presentation.bind(frame, world, VMOD_MODEL_RUNNER, 0); } catch (const std::runtime_error&) { rejected = true; }
    CHECK(rejected && host.frames == rendered);
    host.release_failed = true;
    CHECK(presentation.reset() == VMOD_NOT_FOUND && host.releases == 1);
    host.release_failed = false;
    CHECK(presentation.reset() == VMOD_OK && host.releases == 2);
    CHECK(presentation.reset() == VMOD_OK && host.releases == 2);
}

void render_recipes_cover_all_outfits_and_role_changes(const std::filesystem::path& directory) {
    const auto content = SimulationContent::load(directory);
    unsigned outfits{};
    for (unsigned code = 0; code < 128; ++code) if (valid_appearance(code)) {
        const auto definition = simulation_render_skeleton(*content, code & 3u, code & ~3u);
        std::vector<std::string> names;
        for (const auto& node : definition.nodes) names.push_back(node.name);
        for (const auto role : {VMOD_MODEL_RUNNER, VMOD_MODEL_HUNTER, VMOD_MODEL_INFECTED}) {
            const auto render = simulation_render_skeleton(*content, role, 0, code, names);
            for (const auto& name : names) CHECK(render.find(name).has_value());
            PresentationRig rig(content->assets.skeleton, render, create_skeleton(content->assets.skeleton));
            for (const auto& point : rig.current()) CHECK(finite(point));
        }
        ++outfits;
    }
    CHECK(outfits == 57);
    const auto infected = simulation_render_skeleton(*content, VMOD_MODEL_INFECTED, 0);
    std::vector<std::string> names;
    for (const auto& node : infected.nodes) names.push_back(node.name);
    CHECK(simulation_render_skeleton(*content, VMOD_MODEL_RUNNER, 0, 0, names).nodes.size() >= names.size());
    names.push_back("UnsupportedNativeJoint");
    bool rejected{};
    try { simulation_render_skeleton(*content, VMOD_MODEL_RUNNER, 0, 0, names); } catch (const std::runtime_error&) { rejected = true; }
    CHECK(rejected);
    std::cout << outfits << " outfits and infected role transitions passed\n";
}

void local_role_changes_keep_projecting_the_native_mesh_until_its_replacement() {
    Host host;
    NodeDefinition node; node.name = "MacroNode206";
    host.content.assets.render_parts.at("1.xml").nodes.push_back({node, {}});
    host.content.assets.render_parts.emplace("infected.xml", SkeletonPart{});
    for (const auto& source : host.content.assets.skeleton.nodes) host.native_actor_names.push_back(source.name);
    host.native_actor_names.push_back(node.name);
    SimulationWorld world(host.content.assets, host.content.levels.begin()->second);
    SimulationPresentation presentation(host.api, host.content);
    vmod_scene_frame frame{}; frame.generation = 1;
    std::memcpy(frame.level, "DOWNTOWN_STORY_02.xml", 21);
    presentation.bind(frame, world, VMOD_MODEL_RUNNER, 0);
    CHECK(presentation.present(1, world.state(), 1, 1, &world.state()) == VMOD_OK);
    presentation.bind(frame, world, VMOD_MODEL_INFECTED, 0);
    CHECK(presentation.present(2, world.state(), 1, 1.016, &world.state()) == VMOD_OK && host.releases == 0);
    host.native_actor_names.pop_back(); ++frame.mesh_revision;
    presentation.bind(frame, world, VMOD_MODEL_INFECTED, 0);
    CHECK(presentation.present(3, world.state(), 1, 1.032, &world.state()) == VMOD_OK && host.releases == 0);
}

void native_registry_order_does_not_change_runner_rewards_or_effect_targets() {
    Host host;
    host.runner_order = {2, 0, 3, 1};
    SimulationWorld world(host.content.assets, host.content.levels.begin()->second);
    SimulationPresentation presentation(host.api, host.content);
    vmod_scene_frame frame{}; frame.generation = 1;
    std::memcpy(frame.level, "DOWNTOWN_STORY_02.xml", 21);
    presentation.bind(frame, world, VMOD_MODEL_RUNNER, 0);
    auto confirmed = world.state();
    confirmed.actors[0].collected_items.insert(2);
    confirmed.runners[3].effect_sequence = 1;
    CHECK(presentation.present(1, confirmed, 1, 1, &confirmed) == VMOD_OK);
    CHECK(host.projected[0].runner == 2 && host.projected[1].runner == 4);
    CHECK(host.projected[2].runner == 1 && (host.projected[2].flags & VMOD_SIMULATION_ITEM_CONFIRMED));
    CHECK(host.effects.size() == 1 && host.effects[0].runner == 3);
    presentation.bind(frame, world, VMOD_MODEL_RUNNER, VMOD_MODEL_CAP);
    CHECK(presentation.present(2, confirmed, 1, 1.016, &confirmed) == VMOD_OK);
    CHECK(host.projected[2].runner == 1 && host.effects[0].runner == 3 && host.releases == 0);
    CHECK(presentation.reset() == VMOD_OK);
}

void ambiguous_native_runner_identities_are_rejected_before_projection() {
    Host host;
    auto& runners = host.content.levels.begin()->second.runners;
    auto duplicate = runners[1]; duplicate.id = static_cast<EntityId>(runners.size()); duplicate.name = "other";
    runners.push_back(duplicate);
    SimulationWorld world(host.content.assets, host.content.levels.begin()->second);
    SimulationPresentation presentation(host.api, host.content);
    vmod_scene_frame frame{}; frame.generation = 1;
    std::memcpy(frame.level, "DOWNTOWN_STORY_02.xml", 21);
    bool rejected{};
    try { presentation.bind(frame, world, VMOD_MODEL_RUNNER, 0); }
    catch (const std::runtime_error& error) { rejected = std::string(error.what()).find("ambiguous") != std::string::npos; }
    CHECK(rejected && host.frames == 0 && presentation.generation() == 0);
}

void compiled_native_order_preserves_overlapping_runner_identity() {
    Host host;
    auto& level = host.content.levels.begin()->second;
    auto duplicate = level.runners[1]; duplicate.id = static_cast<EntityId>(level.runners.size()); duplicate.name = "overlap";
    level.runners.push_back(duplicate);
    level.native_order = {4, 2, 0, 3, 1};
    host.runner_order.assign(level.native_order.begin(), level.native_order.end());
    SimulationWorld world(host.content.assets, level);
    SimulationPresentation presentation(host.api, host.content);
    vmod_scene_frame frame{}; frame.generation = 1;
    std::memcpy(frame.level, "DOWNTOWN_STORY_02.xml", 21);
    presentation.bind(frame, world, VMOD_MODEL_RUNNER, 0);
    auto state = world.state();
    state.runners[1].position.x = 100; state.runners[1].color = {1, 0, 0, 1};
    state.runners[4].position.x = 200; state.runners[4].color = {0, 1, 0, 1};
    presentation.advance(state);
    CHECK(presentation.present(1, state, 1, 1) == VMOD_OK);
    CHECK(host.projected[1].runner == 5 && host.projected[1].position[0] == 100 && host.projected[1].color[0] == 1);
    CHECK(host.projected[4].runner == 1 && host.projected[4].position[0] == 200 && host.projected[4].color[1] == 1);
    const auto rendered = host.frames;
    level.native_order[0] = 0;
    bool rejected{};
    try { presentation.bind(frame, world, VMOD_MODEL_RUNNER, 0); } catch (const std::runtime_error&) { rejected = true; }
    CHECK(rejected && host.frames == rendered);
}

void animated_primitives_bind_to_runner_identity_after_their_pivot_has_moved() {
    Host host;
    auto& level = host.content.levels.begin()->second;
    LevelRunnerDefinition model;
    model.id = 4; model.kind = RunnerKind::model; model.name = "truck"; model.position = {100, 200, 0};
    model.authored = {"Model", {{"Type", "1"}, {"X", "430"}, {"Y", "-70"}}, {}};
    level.runners.push_back(model);
    level.primitive_skeletons.emplace("truck", host.content.assets.skeleton);
    level.native_order = {4, 2, 0, 3, 1};
    host.runner_order.assign(level.native_order.begin(), level.native_order.end());
    host.primitive_entity = true; host.primitive_runner = 1;
    SimulationWorld world(host.content.assets, level);
    SimulationPresentation presentation(host.api, host.content);
    vmod_scene_frame frame{}; frame.generation = 1;
    std::memcpy(frame.level, "DOWNTOWN_STORY_02.xml", 21);
    presentation.bind(frame, world, VMOD_MODEL_RUNNER, 0);
    CHECK(presentation.present(1, world.state(), 1, 1) == VMOD_OK);
    CHECK(host.projected[4].runner == 1 && host.projected[4].position[0] == 100);
    CHECK(world.state().primitives[0].skeleton.nodes[0].current.x == 530);
    const auto frames = host.frames;
    host.primitive_runner = 2;
    bool rejected{};
    try { presentation.bind(frame, world, VMOD_MODEL_RUNNER, 0); } catch (const std::runtime_error&) { rejected = true; }
    CHECK(rejected && host.frames == frames);
}

void large_primitive_models_keep_every_node_and_interpolate_their_last_point() {
    for (const auto count : {145u, 241u, 512u}) {
        Host host;
        auto skeleton = host.content.assets.skeleton;
        while (skeleton.nodes.size() < count) {
            NodeDefinition node; node.name = "Bone" + std::to_string(skeleton.nodes.size()); node.mass = 1;
            skeleton.nodes.push_back(node);
        }
        for (const auto& node : skeleton.nodes) host.native_primitive_names.push_back(node.name);
        auto& level = host.content.levels.begin()->second;
        LevelRunnerDefinition model; model.id = 4; model.kind = RunnerKind::model; model.name = "glider";
        model.authored = {"Model", {{"Type", "0"}}, {}};
        level.runners.push_back(model); level.primitive_skeletons.emplace(model.name, skeleton);
        level.native_order = {0, 1, 2, 3, 4};
        host.primitive_entity = true; host.primitive_runner = 5;
        SimulationWorld world(host.content.assets, level);
        SimulationPresentation presentation(host.api, host.content);
        vmod_scene_frame frame{}; frame.generation = 1;
        std::memcpy(frame.level, "DOWNTOWN_STORY_02.xml", 21);
        presentation.bind(frame, world, VMOD_MODEL_RUNNER, 0);
        auto state = world.state();
        const auto initial = state.primitives[0].skeleton.nodes.back().current.x;
        state.primitives[0].skeleton.nodes.back().current.x += 80;
        presentation.advance(state);
        CHECK(presentation.present(1, state, .5f, 1) == VMOD_OK);
        CHECK(host.model_sizes.size() == 2 && host.model_sizes[1] == count);
        CHECK(std::abs(host.model_last_x[1] - initial - 40) < .001f);
        CHECK(presentation.present(2, state, 1, 1.016) == VMOD_OK);
        CHECK(std::abs(host.model_last_x[1] - initial - 80) < .001f);
        CHECK(presentation.reset() == VMOD_OK && host.releases == 1);
    }
}

void cosmetic_flight_runs_locally_once_after_another_players_trigger() {
    Host host;
    auto& level = host.content.levels.begin()->second;
    LevelRunnerDefinition model; model.id = 4; model.kind = RunnerKind::model; model.name = "bird";
    model.authored = {"Model", {{"Type", "1"}}, {}};
    level.runners.push_back(model); level.primitive_skeletons.emplace(model.name, host.content.assets.skeleton);
    level.native_order = {0, 1, 2, 3, 4}; host.primitive_entity = true; host.primitive_runner = 5;
    auto fly = host.content.assets.moves.at("idle"); fly.name = "fly"; fly.velocity.x = 10; fly.binding = true;
    host.content.assets.moves.emplace("fly", fly);
    SimulationWorld world(host.content.assets, level);
    SimulationPresentation presentation(host.api, host.content);
    vmod_scene_frame frame{}; frame.generation = 1;
    std::memcpy(frame.level, "DOWNTOWN_STORY_02.xml", 21);
    presentation.bind(frame, world, VMOD_MODEL_RUNNER, 0);
    CHECK(presentation.present(1, world.state(), 1, 1, &world.state()) == VMOD_OK);
    const auto initial = host.model_last_x[1];
    auto other_player = world.state();
    other_player.presentation.push_back({1, 20, {20, WorldNoticeKind::primitive_animation, {}, 4, "fly", 0}});
    presentation.observe_cosmetics(other_player);
    CHECK(presentation.present(2, world.state(), 1, 1.1, &world.state()) == VMOD_OK);
    const auto flying = host.model_last_x[1]; CHECK(flying > initial);
    CHECK(world.state().primitives[0].skeleton.nodes.back().current.x == initial);
    presentation.observe_cosmetics(other_player);
    auto correction = world.state(); correction.primitives[0].skeleton.nodes.back().current.x = -10000;
    presentation.correct(correction);
    CHECK(presentation.present(3, world.state(), 1, 1.1, &world.state()) == VMOD_OK);
    CHECK(host.model_last_x[1] == flying);
    presentation.bind(frame, world, VMOD_MODEL_RUNNER, 0);
    CHECK(presentation.present(4, world.state(), 1, 1.1, &world.state()) == VMOD_OK);
    CHECK(std::abs(host.model_last_x[1] - flying) < .001f);
}

void bird_sprites_follow_local_time_and_ignore_other_players_duplicate_triggers() {
    Host host;
    auto& level = host.content.levels.begin()->second;
    level.runners[1].object = level.runners[3].object = 0;
    level.runners[1].authored.attributes["Type"] = "2";
    level.runners[3].authored.attributes["ClassName"] = "p_birds1";
    SimulationWorld world(host.content.assets, level);
    SimulationPresentation presentation(host.api, host.content);
    vmod_scene_frame frame{}; frame.generation = 1;
    std::memcpy(frame.level, "DOWNTOWN_STORY_02.xml", 21);
    presentation.bind(frame, world, VMOD_MODEL_RUNNER, 0);
    CHECK(presentation.present(1, world.state(), 1, 1, &world.state()) == VMOD_OK && host.effects.empty());
    auto other = world.state(); other.runners[3].effect_sequence = 7; other.runners[3].effect_tick = 20;
    presentation.observe_cosmetics(other, false);
    auto own = world.state(); own.presentation_sequence = 1;
    own.presentation.push_back({1, 0, {0, WorldNoticeKind::sound, {}, {}, "step1"}});
    CHECK(presentation.present(2, own, 1, 1.01, &own) == VMOD_OK);
    CHECK(host.effects.size() == 2 && host.effects[0].runner == 4 && host.effects[0].age_ticks == 0);
    CHECK(host.effects[0].sequence != host.effects[1].sequence);
    CHECK(!(host.projected[1].flags & VMOD_SIMULATION_RUNNER_VISIBLE));
    const auto sequence = host.effects[0].sequence;
    CHECK(presentation.present(3, world.state(), 1, 1.071, &world.state()) == VMOD_OK);
    CHECK(host.effects[0].sequence == sequence && host.effects[0].age_ticks >= 3);
    other.runners[3].effect_sequence = 100;
    presentation.observe_cosmetics(other, false);
    presentation.correct(world.state());
    CHECK(presentation.present(4, world.state(), 1, 1.131, &world.state()) == VMOD_OK);
    CHECK(host.effects[0].sequence == sequence && host.effects[0].age_ticks >= 7);
    auto paused = world.state(); paused.control.paused = true;
    const auto age = host.effects[0].age_ticks;
    CHECK(presentation.present(5, paused, 1, 1.231, &paused) == VMOD_OK && host.effects[0].age_ticks == age);
    presentation.bind(frame, world, VMOD_MODEL_RUNNER, VMOD_MODEL_CAP);
    CHECK(presentation.present(6, world.state(), 1, 1.231, &world.state()) == VMOD_OK);
    CHECK(host.effects[0].sequence == sequence && host.effects[0].age_ticks == age);
}

void predicted_glass_finishes_locally_through_confirmation_correction_pause_and_rebinding() {
    Host host;
    auto& level = host.content.levels.begin()->second;
    LevelRunnerDefinition model; model.id = 4; model.kind = RunnerKind::model; model.name = "glass";
    model.authored = {"Model", {{"Type", "0"}}, {}};
    level.runners.push_back(model); level.primitive_skeletons.emplace(model.name, host.content.assets.skeleton);
    level.native_order = {0, 1, 2, 3, 4}; host.primitive_entity = true; host.primitive_runner = 5;
    SimulationWorld world(host.content.assets, level);
    SimulationPresentation presentation(host.api, host.content);
    vmod_scene_frame frame{}; frame.generation = 1;
    std::memcpy(frame.level, "DOWNTOWN_STORY_02.xml", 21);
    presentation.bind(frame, world, VMOD_MODEL_RUNNER, 0);
    auto predicted = world.state();
    auto& glass = predicted.primitives[0]; glass.struck = true; glass.lifetime = 150; glass.skeleton.ragdoll = true;
    for (auto& node : glass.skeleton.nodes) node.previous.x = node.current.x - 5;
    presentation.advance(predicted);
    CHECK(presentation.present(1, predicted, 1, 1, &world.state()) == VMOD_OK);
    CHECK(presentation.present(2, predicted, 1, 1.1, &world.state()) == VMOD_OK);
    const auto flying = host.model_last_x[1]; CHECK(flying > 0);
    auto corrected = predicted;
    for (auto& node : corrected.primitives[0].skeleton.nodes) node.current.x = -10000;
    presentation.correct(corrected);
    presentation.observe_cosmetics(corrected, false);
    CHECK(presentation.present(3, corrected, 1, 1.1, &corrected) == VMOD_OK);
    CHECK(host.model_last_x[1] == flying);
    auto paused = corrected; paused.control.paused = true;
    CHECK(presentation.present(4, paused, 1, 1.2, &paused) == VMOD_OK && host.model_last_x[1] == flying);
    presentation.bind(frame, world, VMOD_MODEL_RUNNER, VMOD_MODEL_CAP);
    CHECK(presentation.present(5, corrected, 1, 1.2, &corrected) == VMOD_OK);
    CHECK(std::abs(host.model_last_x[1] - flying) < .001f);
    CHECK(presentation.present(6, corrected, 1, 1.3, &corrected) == VMOD_OK && host.model_last_x[1] > flying);
    world.restore(predicted); world.tick();
    CHECK(world.state().primitives[0].lifetime == 149);
    CHECK(world.state().primitives[0].skeleton.nodes == predicted.primitives[0].skeleton.nodes);
}

void predicted_birds_do_not_wait_for_confirmation_or_restart_after_a_prediction_rewind() {
    Host host;
    auto& level = host.content.levels.begin()->second;
    level.runners[3].authored.attributes["ClassName"] = "p_birds1";
    SimulationWorld world(host.content.assets, level);
    SimulationPresentation presentation(host.api, host.content);
    vmod_scene_frame frame{}; frame.generation = 1;
    std::memcpy(frame.level, "DOWNTOWN_STORY_02.xml", 21);
    presentation.bind(frame, world, VMOD_MODEL_RUNNER, 0);
    auto predicted = world.state(); predicted.runners[3].effect_sequence = 1;
    CHECK(presentation.present(1, predicted, 1, 1, &world.state()) == VMOD_OK && host.effects.size() == 1);
    const auto sequence = host.effects[0].sequence;
    presentation.correct(world.state());
    CHECK(presentation.present(2, world.state(), 1, 1.1, &world.state()) == VMOD_OK);
    CHECK(host.effects[0].sequence == sequence && host.effects[0].age_ticks >= 5);
    predicted.runners[3].effect_sequence = 20;
    CHECK(presentation.present(3, predicted, 1, 1.2, &predicted) == VMOD_OK);
    CHECK(host.effects[0].sequence == sequence && host.effects[0].age_ticks >= 11);
}

void preparation_hides_the_actor_until_release() {
    Host host;
    SimulationWorld world(host.content.assets, host.content.levels.begin()->second);
    SimulationPresentation presentation(host.api, host.content);
    vmod_scene_frame frame{}; frame.generation = 1;
    std::memcpy(frame.level, "DOWNTOWN_STORY_02.xml", 21);
    presentation.bind(frame, world, VMOD_MODEL_RUNNER, 0);
    auto state = world.state();
    state.actors[0].visible = true;
    CHECK(presentation.present(1, state, 1, 1, &state, true) == VMOD_OK && !host.actor_visible);
    CHECK(presentation.present(2, state, 1, 1.1, &state, false) == VMOD_OK && host.actor_visible);
}

void messages_use_original_translations_and_stop_fading_during_pause() {
    SimulationContent content;
    for (const auto& descriptor : mode_descriptors)
        CHECK(content.supports_mode(descriptor.mode) == descriptor.simulation_support);
    CHECK(!content.supports_mode(static_cast<Mode>(255)));
    content.assets.messages["track_far_txt"] = {{"eng", "You fell too far behind!"}, {"rus", "Original Russian text"}};
    WorldState world; world.tick = 15; world.presentation_sequence = 1;
    WorldNotice notice{0, WorldNoticeKind::message, {}, {}, "track_far_txt", 60,
        {{"Color", "#FF000080"}, {"AppearStyle", "Fade"}, {"DisappearStyle", "Fade"}}};
    world.presentation.push_back({1, 0, notice});
    auto messages = simulation_messages(content, world, 1024, 768, "rus");
    CHECK(messages.size() == 1 && messages[0].text == "Original Russian text" && messages[0].color[0] == 1
        && messages[0].color[1] == 0 && std::abs(messages[0].color[3] - 64.f / 255) < .001f);
    world.tick += 90; world.control.paused_ticks = 90;
    CHECK(simulation_messages(content, world, 1024, 768, "unknown")[0].text == "You fell too far behind!");
    CHECK(simulation_messages(content, world, 1024, 768, "rus")[0].color == messages[0].color);
    world.tick = 210;
    CHECK(simulation_messages(content, world, 1024, 768, "rus").empty());
}

void npc_electricity_supports_multiple_pursuers_and_keeps_captured_targets_separate() {
    SimulationContent content;
    for (const auto& name : {"NNeck", "NPivot", "NKnee_1", "NKnee_2", "NElbow_1", "NElbow_2", "NKnuckles_1", "NKnuckles_2"}) {
        NodeDefinition node; node.name = name; node.mass = 1; content.assets.skeleton.nodes.push_back(node);
    }
    WorldState world; world.tick = 20;
    for (ActorId id = 1; id <= 3; ++id) {
        WorldActor actor; actor.movement.id = id; actor.movement.skeleton = create_skeleton(content.assets.skeleton);
        position_skeleton(content.assets.skeleton, actor.movement.skeleton, {static_cast<float>(id * 10), 0, 0});
        world.actors.push_back(std::move(actor));
    }
    world.presentation.push_back({1, 10, {10, WorldNoticeKind::effect, 2, {}, "taser-charge", 1}});
    world.presentation.push_back({2, 15, {15, WorldNoticeKind::effect, 3, {}, "taser-charge", 1}});
    auto effects = simulation_electricity(content, world, world, true);
    CHECK(effects.size() == 2 && effects[0].actor != effects[1].actor && effects[0].kind == VMOD_HUNTER_CHARGE);
    CHECK(effects[0].points[0][0] == 20 && effects[1].points[0][0] == 30);
    world.presentation.push_back({3, 19, {19, WorldNoticeKind::effect, 2, {}, "taser-capture", 1}});
    effects = simulation_electricity(content, world, world, true);
    CHECK(effects.size() == 2 && effects[0].kind == VMOD_HUNTER_CHARGE && effects[1].kind == VMOD_HUNTER_CATCH);
    CHECK(effects[1].origin[0] == 10 && effects[1].points[0][0] == 10);
    CHECK(simulation_electricity(content, world, world, false).size() == 1);
    world.tick += 100; world.control.paused_ticks = 100;
    CHECK(simulation_electricity(content, world, world, true)[1].age == effects[1].age);
    world.presentation.push_back({4, 20, {20, WorldNoticeKind::effect, 3, {}, "taser-stop", 1}});
    world.tick += 60;
    CHECK(simulation_electricity(content, world, world, true).empty());
}

}

int main(int argc, char** argv) {
    const auto result = run_tests({projections_interpolate_objects_and_separate_predicted_pickups_from_confirmed_rewards,
        local_role_changes_keep_projecting_the_native_mesh_until_its_replacement,
        native_registry_order_does_not_change_runner_rewards_or_effect_targets,
        ambiguous_native_runner_identities_are_rejected_before_projection,
        compiled_native_order_preserves_overlapping_runner_identity,
        animated_primitives_bind_to_runner_identity_after_their_pivot_has_moved,
        large_primitive_models_keep_every_node_and_interpolate_their_last_point,
        cosmetic_flight_runs_locally_once_after_another_players_trigger,
        bird_sprites_follow_local_time_and_ignore_other_players_duplicate_triggers,
        predicted_glass_finishes_locally_through_confirmation_correction_pause_and_rebinding,
        predicted_birds_do_not_wait_for_confirmation_or_restart_after_a_prediction_rewind,
        preparation_hides_the_actor_until_release, messages_use_original_translations_and_stop_fading_during_pause,
        npc_electricity_supports_multiple_pursuers_and_keeps_captured_targets_separate});
    try { if (!result && argc == 2) render_recipes_cover_all_outfits_and_role_changes(argv[1]); }
    catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
    return result;
}