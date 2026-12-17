#include "animation/animation_player.hpp"
#include "authority/checkpoint.hpp"
#include "world/geometry.hpp"
#include "movement/movement_rules.hpp"
#include "assets/script_value.hpp"
#include "world/world.hpp"
#include "world/world_checkpoint.hpp"
#include "animation/presentation_rig.hpp"
#include "authority/authority_wire.hpp"
#include "../test.hpp"

#include <algorithm>
#include <bit>
#include <chrono>
#include <fstream>
#include <limits>

using namespace multiplayer::simulation;

namespace {

template<class Function>
bool rejects(Function function) {
    try { function(); } catch (const std::exception&) { return true; }
    return false;
}

void native_runner_order_requires_a_complete_permutation() {
    const auto path = std::filesystem::temp_directory_path() / ("vector-native-order-"
        + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".json");
    const auto load = [&](std::string_view order) {
        {
            std::ofstream output(path);
            output << R"({"schema":1,"level":"TEST","objects":[{"id":0,"parent":null,"name":"test","children":[],"properties":[]}],
                "runners":[{"id":0,"object":0,"tag":"Image","attributes":{},"children":[],"position":[0,0,0],"factor":1},
                    {"id":1,"object":0,"tag":"Image","attributes":{},"children":[],"position":[0,0,0],"factor":1}],
                "quad_order":[],"models":[],"primitive_skeletons":{})" << order << '}';
        }
        return load_level_assets(path);
    };
    try {
        CHECK(load("").native_order.empty());
        CHECK(load(R"(,"native_order":[1,0])").native_order == std::vector<EntityId>{1, 0});
        for (const auto order : {R"(,"native_order":[])", R"(,"native_order":[0])", R"(,"native_order":[0,0])",
                                 R"(,"native_order":[0,2])", R"(,"native_order":[0,1,2])"})
            CHECK(rejects([&] { load(order); }));
    } catch (...) {
        std::filesystem::remove(path);
        throw;
    }
    std::filesystem::remove(path);
}

void append_integer(std::vector<std::byte>& bytes, std::uint32_t value) {
    for (unsigned shift = 0; shift < 32; shift += 8) bytes.push_back(static_cast<std::byte>((value >> shift) & 255));
}

void append_float(std::vector<std::byte>& bytes, float value) {
    append_integer(bytes, std::bit_cast<std::uint32_t>(value));
}

SkeletonDefinition simple_skeleton() {
    SkeletonDefinition definition;
    NodeDefinition pivot;
    pivot.name = "NPivot";
    pivot.mass = 1;
    definition.nodes.push_back(pivot);
    pivot.name = "body";
    definition.nodes.push_back(pivot);
    return definition;
}

MoveDefinition simple_move() {
    MoveDefinition move;
    move.name = "fixture";
    move.pivot_node = "NPivot";
    move.mirror = false;
    return move;
}

void animation_format_and_invalid_data() {
    std::vector<std::byte> bytes;
    append_integer(bytes, 1);
    bytes.push_back(std::byte{1});
    append_integer(bytes, 1);
    for (const auto value : {1.f, 2.f, 3.f}) append_float(bytes, value);
    CHECK(decode_animation(bytes).frames.at(0).at(0) == Vector3{1, -2, 3});
    auto invalid = bytes;
    invalid.pop_back();
    CHECK(rejects([&] { decode_animation(invalid); }));
    invalid = bytes;
    invalid.push_back(std::byte{});
    CHECK(rejects([&] { decode_animation(invalid); }));
    invalid = bytes;
    invalid[5] = std::byte{255};
    CHECK(rejects([&] { decode_animation(invalid); }));
    invalid = bytes;
    invalid.resize(9);
    append_float(invalid, std::numeric_limits<float>::infinity());
    append_float(invalid, 0);
    append_float(invalid, 0);
    CHECK(rejects([&] { decode_animation(invalid); }));
}

void quadratic_pose_sampling_and_direction() {
    const auto definition = simple_skeleton();
    const auto move = simple_move();
    const AnimationClip clip{{{{0, 0, 0}, {6, 0, 0}}, {{0, 0, 0}, {10, 0, 0}}}};
    const float expected[]{1.f / 3.f, 4.f / 3.f, 3.f, 44.f / 9.f, 59.f / 9.f, 8.f};
    for (const auto reverse : {false, true}) {
        auto state = create_skeleton(definition);
        MovePlaybackState playback;
        start_move(definition, state, playback, move, clip, reverse);
        for (const auto position : expected) {
            CHECK(step_move(definition, state, playback, move));
            CHECK(std::abs(state.nodes[1].current.x - (reverse ? -position : position)) < .000001f);
            CHECK(state.nodes[0].current == Vector3{});
        }
        CHECK(!step_move(definition, state, playback, move));
    }
}

void inertia_and_bound_trajectory() {
    auto definition = simple_skeleton();
    auto state = create_skeleton(definition);
    state.nodes[0].current.x = 2;
    state.nodes[1].current.x = 2;
    MovePlaybackState playback;
    auto move = simple_move();
    move.binding = true;
    move.type = 2;
    move.velocity = {3, -4, 0};
    move.gravity = {0, 1, 0};
    const AnimationClip clip{{{{0, 0, 0}, {6, 0, 0}}, {{0, 0, 0}, {10, 0, 0}}}};
    start_move(definition, state, playback, move, clip);
    CHECK(playback.frames[0][0].x == 1);
    CHECK(playback.frames[1][0].x == 3);
    CHECK(playback.target_path[0] == Vector3{6, -4, 0});
    CHECK(playback.target_path[1] == Vector3{9, -7, 0});
    CHECK(playback.velocities[0] == Vector3{3, -3, 0});
    CHECK(playback.velocities[1] == Vector3{3, -2, 0});
    start_move(definition, state, playback, move, clip);
    CHECK(playback.target_path[0] == Vector3{9, -7, 0});
}

void node_physics_and_constraint_order() {
    auto definition = simple_skeleton();
    definition.nodes[1].position.x = 4;
    definition.nodes[1].mass = 3;
    definition.edges.push_back({0, 1, 2, false});
    auto state = create_skeleton(definition);
    state.ragdoll = true;
    step_node_physics(definition, state);
    CHECK(state.nodes[0].current == Vector3{1.5f, .4f, 0});
    CHECK(state.nodes[1].current == Vector3{3.5f, .4f, 0});
    CHECK(state.nodes[1].previous == Vector3{4, 0, 0});
    definition.nodes[0].fixed = true;
    state = create_skeleton(definition);
    state.nodes[1].previous.x = 2;
    step_node_physics(definition, state);
    CHECK(state.nodes[1].current == Vector3{4, 0, 0});
    definition.edges.clear();
    definition.nodes[1].cloth = true;
    definition.nodes[1].attenuation = .5f;
    state = create_skeleton(definition);
    state.nodes[1].previous.x = 2;
    step_node_physics(definition, state);
    CHECK(state.nodes[1].current == Vector3{5, .4f, 0});
}

void rejected_transition_preserves_actor() {
    const auto definition = simple_skeleton();
    const auto move = simple_move();
    const AnimationClip clip{{{{0, 0, 0}, {6, 0, 0}}}};
    auto state = create_skeleton(definition);
    MovePlaybackState playback;
    start_move(definition, state, playback, move, clip);
    const auto before_state = state;
    const auto before_playback = playback;
    auto invalid = move;
    invalid.pivot_node = "missing";
    CHECK(rejects([&] { start_move(definition, state, playback, invalid, clip); }));
    CHECK(state == before_state);
    CHECK(playback == before_playback);
}

void translated_checkpoint_continuation() {
    const auto definition = simple_skeleton();
    const auto move = simple_move();
    const AnimationClip clip{{{{0, 0, 0}, {6, 0, 0}}, {{0, 0, 0}, {10, 0, 0}}, {{0, 0, 0}, {14, 0, 0}}}};
    auto server = create_skeleton(definition);
    MovePlaybackState authoritative;
    start_move(definition, server, authoritative, move, clip);
    CHECK(step_move(definition, server, authoritative, move));
    const auto checkpoint = save_playback_checkpoint({server, authoritative});
    auto predicted = server;
    auto prediction = authoritative;
    translate_move(predicted, prediction, {100, 0, 0});
    CHECK(step_move(definition, predicted, prediction, move));
    CHECK(predicted != server);
    auto restored = restore_playback_checkpoint(checkpoint, definition, move);
    predicted = std::move(restored.skeleton);
    prediction = std::move(restored.playback);
    for (int tick = 0; tick < 8; ++tick) {
        step_move(definition, server, authoritative, move);
        step_move(definition, predicted, prediction, move);
        CHECK(predicted == server);
        CHECK(prediction == authoritative);
    }
    CHECK(rejects([&] { restore_playback_checkpoint(checkpoint.substr(0, checkpoint.size() - 1), definition, move); }));
    auto other_move = move;
    other_move.name = "another";
    CHECK(rejects([&] { restore_playback_checkpoint(checkpoint, definition, other_move); }));
}

void cloth_frame_width_and_mirrored_limbs() {
    auto definition = simple_skeleton();
    definition.nodes[0].name = "NHeel_1";
    definition.nodes[1].name = "NHeel_2";
    definition.nodes[1].position.x = 10;
    auto move = simple_move();
    move.pivot_node = "NHeel_1";
    move.mirror = true;
    const AnimationClip clip{{{{10, 0, 0}, {0, 0, 0}, {50, 0, 0}},
                              {{10, 0, 0}, {0, 0, 0}, {60, 0, 0}}}};
    auto state = create_skeleton(definition);
    MovePlaybackState playback;
    start_move(definition, state, playback, move, clip);
    CHECK(playback.pivot == 1);
    CHECK(playback.frames[2][0].x == -10);
    CHECK(playback.frames[2][1].x == 0);
    CHECK(playback.frames[2][2].x == 40);
    CHECK(step_move(definition, state, playback, move));
    CHECK(state.nodes.size() == 2);
    CHECK(playback.buffer[0].size() == 3);
    const auto restored = restore_playback_checkpoint(save_playback_checkpoint({state, playback}), definition, move);
    CHECK(restored.skeleton == state);
    CHECK(restored.playback == playback);
    move.mirror = false;
    start_move(definition, state, playback, move, clip);
    CHECK(playback.pivot == 0);
}

void macro_nodes_and_platform_translation() {
    auto definition = simple_skeleton();
    NodeDefinition macro;
    macro.name = "center";
    macro.type = NodeType::macro;
    macro.macro = {{0, .25f}, {1, .75f}};
    definition.nodes[1].position = {4, 8, 0};
    definition.nodes.push_back(macro);
    auto state = create_skeleton(definition);
    CHECK(state.nodes[2].current == Vector3{3, 6, 0});
    auto move = simple_move();
    move.binding = true;
    move.velocity = {1, 0, 0};
    const AnimationClip clip{{{{0, 0, 0}, {4, 8, 0}, {3, 6, 0}},
                              {{0, 0, 0}, {4, 8, 0}, {3, 6, 0}}}};
    MovePlaybackState playback;
    start_move(definition, state, playback, move, clip);
    CHECK(step_move(definition, state, playback, move));
    auto transported = state;
    auto transported_playback = playback;
    translate_move(transported, transported_playback, {10, 20, 0});
    CHECK(transported_playback.velocities == playback.velocities);
    CHECK(transported_playback.target_path[0] == playback.target_path[0] + Vector3{10, 20, 0});
    for (int tick = 0; tick < 5; ++tick) {
        CHECK(step_move(definition, state, playback, move));
        CHECK(step_move(definition, transported, transported_playback, move));
        for (std::size_t node = 0; node < state.nodes.size(); ++node) {
            const auto displacement = transported.nodes[node].current - state.nodes[node].current;
            CHECK(std::abs(displacement.x - 10) < .00001f);
            CHECK(std::abs(displacement.y - 20) < .00001f);
        }
    }
}

void swept_detectors_and_sloping_platforms() {
    const auto quad = rectangle_geometry({0, 0, 0}, 100, 20);
    CHECK(intersect_segments({{-1, 0, 0}, {1, 0, 0}}, {{0, -1, 0}, {0, 1, 0}}) == Vector3{});
    CHECK(!intersect_segments({{0, 0, 0}, {1, 0, 0}}, {{1, -1, 0}, {1, 1, 0}}));
    DetectorState detector;
    detector.delta = {10, 0, 0};
    reset_detector(detector, {50, -5, 0});
    update_detector(detector, {50, -5, 0});
    update_detector(detector, {50, 5, 0});
    const auto before = detector;
    const auto affiliation = detector_affiliation(quad, detector, {});
    CHECK(affiliation.type == 1);
    CHECK(detector_side(quad, detector, affiliation, DetectorType::horizontal, 1) == 0);
    detector_affiliation(quad, detector, {2, 0, 0});
    CHECK(detector == before);
    const auto pushed = push_from_quad(quad, {{50, 5, 0}, {50, -5, 0}});
    CHECK(pushed && pushed->start == Vector3{50, 0, 0} && pushed->end == Vector3{50, 0, 0});
    const auto slope = trapezoid_geometry({}, 100, 20, 40);
    CHECK(slope.size(1) == Vector3{100, 20, 0});
    CHECK(slope.size(-1) == Vector3{100, 40, 0});
    CHECK(slope.contains({90, -15, 0}));
    CHECK(!slope.contains({10, -10, 0}));
    CHECK(slope.contains({0, 0, 0}, true));
    CHECK(!slope.contains({0, 0, 0}, false));
}

void buffered_input_and_reaction_conditions() {
    InputBuffer input;
    input.press(ActionKey::up);
    for (unsigned tick = 0; tick < 21; ++tick) {
        input.tick();
        CHECK(input.key == ActionKey::up);
    }
    input.tick();
    CHECK(input.key == ActionKey::none);
    CHECK(matches_key(ActionKey::right, ActionKey::left, -1));
    CHECK(!matches_key(ActionKey::right, ActionKey::left, 1));
    Reaction reaction;
    reaction.move = "vault";
    reaction.sides = {0};
    reaction.inside_horizontal = true;
    reaction.conditions = {{DeltaMetric::width, DeltaSource::horizontal, -1, 80.f, 120.f},
                           {DeltaMetric::x, DeltaSource::horizontal, 0, 40.f, 60.f}};
    ReactionContext context;
    context.side = 0;
    context.obstacles[0] = ObstacleQuery{rectangle_geometry({}, 100, 20), {50, 0, 0}, 0};
    CHECK(allows_reaction(reaction, context));
    context.direction = -1;
    CHECK(allows_reaction(reaction, context));
    context.obstacles[0]->geometry = rectangle_geometry({}, 200, 20);
    CHECK(!allows_reaction(reaction, context));
    context.obstacles[0]->geometry = rectangle_geometry({}, 100, 20);
    context.obstacles[0]->slope = 2;
    reaction.slopes_horizontal = {1};
    CHECK(allows_reaction(reaction, context));
    context.direction = 1;
    CHECK(!allows_reaction(reaction, context));
    context.obstacles[0].reset();
    CHECK(!allows_reaction(reaction, context));
}

void world_owned_random_reaction_selection() {
    Reaction first, second, third;
    first.move = "first"; second.move = "second"; third.move = "third";
    first.priority = 1; second.priority = third.priority = 2;
    const Reaction* choices[]{&first, &second, &third};
    ReactionContext context;
    SimulationRandom random{42}, replay{42};
    bool second_selected{}, third_selected{};
    for (int tick = 0; tick < 128; ++tick) {
        const auto* chosen = select_reaction(choices, context, random);
        CHECK(chosen == select_reaction(choices, context, replay));
        CHECK(chosen != &first);
        second_selected |= chosen == &second;
        third_selected |= chosen == &third;
    }
    CHECK(second_selected && third_selected);
    const auto checkpoint = random;
    const auto next = random.next();
    random = checkpoint;
    CHECK(random.next() == next);
}

AuthoredElement authored(std::string tag, std::map<std::string, std::string> attributes = {},
                         std::vector<AuthoredElement> children = {}) {
    return {std::move(tag), std::move(attributes), std::move(children)};
}

void script_numeric_expressions_and_model_values() {
    const ScriptResolver resolve = [](std::string_view name) -> ScriptScalar {
        if (name == "_speed") return std::int32_t{5};
        if (name == "?getModel[Player].animationFrame") return std::int32_t{7};
        throw std::invalid_argument("Unexpected script fixture variable");
    };
    CHECK(script_number(evaluate_script("{(_speed-1)*3+?getModel[Player].animationFrame}", resolve)) == 19.f);
    CHECK(script_number(evaluate_script("{9%4+2^3}", resolve)) == 9.f);
    CHECK(script_equal(evaluate_script("RunForward", resolve), ScriptScalar{std::string("RunForward")}));
    CHECK(script_equal(ScriptScalar{1.9f}, ScriptScalar{std::int32_t{1}}));
    CHECK(rejects([&] { evaluate_script("{1/0}", resolve); }));
    CHECK(rejects([&] { evaluate_script("{(_speed+1}", resolve); }));
    CHECK(rejects([&] { evaluate_script("{_unknown+1}", resolve); }));
}

void script_integers_follow_the_original_leading_number_rule() {
    const ScriptResolver resolve = [](std::string_view) -> ScriptScalar { throw std::invalid_argument("Unexpected script variable"); };
    CHECK(script_integer(declare_script_variable("42|0").scalar) == 42);
    CHECK(script_integer(evaluate_script("42|0", resolve)) == 42);
    CHECK(script_integer(declare_script_variable("-7|1").scalar) == -7 && script_integer(declare_script_variable("+7|1").scalar) == 7);
    CHECK(script_string(declare_script_variable("42|0").scalar) == "42|0");
    CHECK(script_string(declare_script_variable("360WallHop").scalar) == "360WallHop");
    for (const auto* text : {"", "|42", "Respawn", "+", "-", " 42", "4.2|0", "99999999999|0"})
        CHECK(rejects([&] { script_integer(declare_script_variable(text).scalar); }));
    CHECK(rejects([&] { evaluate_script("{42|0+1}", resolve); }));
}

void cosmetic_constraints_preserve_the_predicted_body_and_derive_skin_nodes() {
    SkeletonDefinition body;
    NodeDefinition pivot; pivot.name = "NPivot"; pivot.mass = 1; pivot.position = {0, 0, 0};
    body.nodes.push_back(pivot);
    auto anchor = pivot; anchor.name = "Anchor"; anchor.position.x = 10; body.nodes.push_back(anchor);
    SkeletonPart part;
    NodeDefinition cloth; cloth.name = "Cloth"; cloth.mass = .1f; cloth.attenuation = .1f; cloth.cloth = true; cloth.position = {10, 10, 0};
    part.nodes.push_back({cloth, {}});
    NodeDefinition skin; skin.name = "Skin"; skin.type = NodeType::macro;
    part.nodes.push_back({skin, {{"NPivot", .5f}, {"Anchor", .5f}}});
    part.edges.push_back({"Anchor", "Cloth", 10, false});
    const SkeletonPart* parts[]{&part};
    auto state = create_skeleton(body); position_skeleton(body, state, {100, 20, 0});
    PresentationRig rig(body, compose_skeleton(body, parts), state);
    CHECK(rig.current()[rig.definition().require("Skin")] == Vector3(105, 20, 0));
    for (int tick = 0; tick < 12; ++tick) {
        for (auto& node : state.nodes) { node.previous = node.current; node.current.x += 2; }
        const auto immutable = state;
        rig.advance(state);
        CHECK(state == immutable);
        CHECK(rig.current()[rig.definition().require("Anchor")] == state.nodes[1].current);
        CHECK(finite(rig.current()[rig.definition().require("Cloth")]));
        CHECK(rig.sample(0) == rig.previous() && rig.sample(1) == rig.current());
    }
    state.nodes[0].current.x += 3;
    rig.correct(state);
    CHECK(rig.current()[rig.definition().require("NPivot")] == state.nodes[0].current);
    CHECK(rejects([&] { compose_skeleton(body, std::array<const SkeletonPart*, 2>{&part, &part}); }));
    CHECK(rejects([&] { rig.sample(std::numeric_limits<float>::quiet_NaN()); }));
}

std::pair<SimulationAssets, LevelAssets> scripted_world_fixture() {
    SimulationAssets assets;
    const std::string names[]{"NPivot", "COM", "DetectorH", "DetectorV", "Camera", "NToe_1", "NToe_2", "NHeel_1", "NHeel_2"};
    for (const auto& name : names) {
        NodeDefinition node;
        node.name = name; node.mass = 1; node.collidable = name == "COM";
        node.position.y = -100;
        assets.skeleton.nodes.push_back(node);
    }
    auto move = simple_move();
    move.name = "idle";
    move.file_name = "idle.bin";
    assets.moves.emplace(move.name, move);
    AnimationFrame pose(assets.skeleton.nodes.size(), {0, -100, 0});
    assets.clips.emplace("idle.bin", AnimationClip{{pose, pose, pose}});
    assets.rules.moves.emplace("idle", MoveRules{});
    LevelAssets level;
    level.level = "synthetic-timer";
    level.objects.push_back({0, {}, "test", {}, {}});
    level.models.push_back(authored("Model", {{"Name", "Player"}, {"Type", "1"}, {"AI", "0"}, {"BirthSpawn", "DefaultSpawn"}}));
    LevelRunnerDefinition spawn;
    spawn.kind = RunnerKind::spawn; spawn.name = "DefaultSpawn";
    spawn.authored = authored("Spawn", {{"Animation", "idle|0"}});
    level.runners.push_back(spawn);
    return {std::move(assets), std::move(level)};
}

void primitive_model_offsets_do_not_change_the_generic_runner_basis() {
    auto [assets, level] = scripted_world_fixture();
    LevelRunnerDefinition model;
    model.id = 1; model.kind = RunnerKind::model; model.name = "truck"; model.position = {100, 200, 0};
    model.authored = authored("Model", {{"Type", "1"}, {"X", "430"}, {"Y", "-70"}});
    level.runners.push_back(model);
    level.primitive_skeletons.emplace("truck", simple_skeleton());
    SimulationWorld world(assets, level);
    CHECK(world.state().runners[1].position == Vector3{100, 200, 0});
    CHECK(world.state().primitives.size() == 1);
    const auto& pivot = world.state().primitives[0].skeleton.nodes[0];
    CHECK(pivot.current == Vector3{530, 130, 0} && pivot.previous == pivot.current);
}

void world_transformations_move_nested_objects_and_restore() {
    auto [assets, level] = scripted_world_fixture();
    level.objects[0].children.push_back(1);
    const auto interval = authored("MoveInterval", {{"FramesToMove", "4"}, {"Delay", "2"}}, {
        authored("Point", {{"X", "0"}, {"Y", "0"}}), authored("Point", {{"X", "10"}, {"Y", "0"}}),
        authored("Point", {{"X", "20"}, {"Y", "0"}})});
    level.objects.push_back({1, 0, "lift", {}, {authored("Properties", {}, {authored("Dynamic", {}, {
        authored("Transformation", {{"Name", "Lift"}}, {authored("Move", {{"Cycle", "1"}}, {interval}),
            authored("Color", {{"Frames", "4"}, {"ColorStart", "#FFFFFFFF"}, {"ColorFinish", "#FFFFFF00"}})})})})}});
    LevelRunnerDefinition platform;
    platform.id = 1; platform.object = 1; platform.kind = RunnerKind::platform;
    platform.position = {1000, 1000, 0}; platform.authored = authored("Platform", {{"Width", "20"}, {"Height", "10"}});
    level.runners.push_back(platform);
    LevelRunnerDefinition trigger;
    trigger.id = 2; trigger.kind = RunnerKind::trigger; trigger.position = {2000, 2000, 0};
    trigger.trigger_program = authored("TriggerProgram", {}, {authored("Loop", {}, {
        authored("Events", {}, {authored("OnStartGame")}), authored("Actions", {}, {authored("Transform", {{"Name", "Lift"}})})})});
    level.runners.push_back(trigger);
    LevelRunnerDefinition image;
    image.id = 3; image.object = 1; image.kind = RunnerKind::image; image.position = platform.position;
    level.runners.push_back(image);
    SimulationWorld uninterrupted(assets, level);
    CHECK(uninterrupted.state().transformations.size() == 2);
    uninterrupted.tick(); uninterrupted.tick();
    CHECK(uninterrupted.state().runners[1].position.x == 1000);
    uninterrupted.tick();
    CHECK(uninterrupted.state().runners[1].position.x == 1005);
    CHECK(uninterrupted.state().runners[1].velocity.x == 5);
    CHECK(uninterrupted.state().runners[1].color[3] == 1.f);
    CHECK(uninterrupted.state().runners[3].color[3] == .25f);
    const auto checkpoint = read_world_checkpoint(save_world_checkpoint(uninterrupted.state()));
    SimulationWorld restored(assets, level);
    restored.restore(checkpoint);
    auto invalid = checkpoint;
    invalid.transformations[0].motions[0].step = 999;
    CHECK(rejects([&] { restored.restore(invalid); }));
    CHECK(restored.state() == checkpoint);
    for (unsigned tick = 3; tick < 15; ++tick) {
        uninterrupted.tick(); restored.tick();
        CHECK(uninterrupted.state() == restored.state());
        CHECK(uninterrupted.notices() == restored.notices());
    }
    CHECK(uninterrupted.state().runners[1].position.x == 1040);
    CHECK(uninterrupted.state().runners[1].velocity == Vector3{});
    CHECK(uninterrupted.state().runners[1].color[3] == 1.f);
    CHECK(uninterrupted.state().runners[3].color[3] == 0);
    CHECK(uninterrupted.state().runners[3].position == uninterrupted.state().runners[1].position);
    CHECK(uninterrupted.state().runners[0].position == Vector3{});
    CHECK(uninterrupted.state().transformations.empty());
    CHECK(uninterrupted.state().delayed_jobs.empty());
}

void authoritative_directives_replay_with_inputs_and_checkpoint_repair() {
    auto [assets, level] = scripted_world_fixture();
    WorldAuthority authority(assets, level, {}, 9);
    WorldPrediction predicted(assets, level, {}, 9);
    for (unsigned tick = 0; tick < 30; ++tick) CHECK(predicted.advance());
    const auto pause = authority.control({WorldControlKind::pause, 1});
    CHECK(read_world_directive(write_world_directive(pause)) == pause);
    CHECK(predicted.accept(pause));
    CHECK(!predicted.accept(pause));
    CHECK(predicted.predicted().state().control.paused);
    CHECK(predicted.predicted().state().tick == 30);
    for (unsigned tick = 0; tick < 10; ++tick) authority.advance();
    const auto paused = authority.frame(0);
    CHECK(predicted.receive(read_authority_frame(write_authority_frame(paused))) == Reconciliation::advanced);
    CHECK(predicted.confirmed().state() == authority.world().state());
    CHECK(authority.world().state().control.paused_ticks == 10);
    const auto resume = authority.control({WorldControlKind::pause, 0});
    CHECK(predicted.accept(resume));
    CHECK(!predicted.predicted().state().control.paused);
    authority.control({WorldControlKind::speed_bonus, .25f});
    const auto input = predicted.press(ActionKey::up);
    CHECK(authority.submit(input) == InputAdmission::accepted);
    for (unsigned tick = 10; tick < 40; ++tick) authority.advance();
    const auto frame = authority.frame(10);
    auto missing = frame;
    missing.directives.pop_back();
    const auto confirmed_before = predicted.confirmed().state();
    CHECK(predicted.receive(missing) == Reconciliation::history_gap);
    CHECK(predicted.confirmed().state() == confirmed_before);
    const auto received = read_authority_frame(write_authority_frame(frame));
    CHECK(received.confirmed_directive == 3 && received.directives == frame.directives);
    CHECK(predicted.receive(received) == Reconciliation::advanced);
    CHECK(predicted.confirmed().state() == authority.world().state());
    CHECK(predicted.confirmed().state().control.speed_bonus == .25f);
    CHECK(authority.world().state().control.paused_ticks == 10 && authority.world().state().tick == 40);
    WorldPrediction repaired(assets, level, {}, 9);
    CHECK(repaired.accept(pause));
    repaired.repair(9, frame.confirmed_sequence, read_world_checkpoint(save_world_checkpoint(authority.world().state())), frame.confirmed_directive);
    CHECK(repaired.predicted().state() == authority.world().state());
    CHECK(!repaired.accept(pause));
    const auto slowdown = authority.control({WorldControlKind::speed_bonus, -.5f});
    CHECK(repaired.accept(read_world_directive(write_world_directive(slowdown))));
    authority.advance();
    CHECK(authority.world().state().control.speed_applied == .5f);
    const auto slowed = read_world_checkpoint(save_world_checkpoint(authority.world().state()));
    repaired.repair(9, frame.confirmed_sequence, slowed, slowdown.sequence);
    CHECK(repaired.predicted().state() == slowed);
    auto malformed = write_world_directive(pause);
    malformed.back() = static_cast<char>(0xff);
    CHECK(rejects([&] { read_world_directive(malformed); }));
    CHECK(rejects([&] { authority.control({WorldControlKind::speed_bonus, std::numeric_limits<float>::quiet_NaN()}); }));
}

void crouch_uses_the_run_group_at_the_end_of_another_move() {
    auto [assets, level] = scripted_world_fixture();
    SimulationWorld before(assets, level);
    before.control({WorldControlKind::crouch_enabled, 1});
    before.press(1, ActionKey::crouch);
    CHECK(!before.state().control.crouching);
    MovementInterval tail;
    tail.first = 0; tail.last = 1; tail.run_group = true;
    assets.rules.moves.at("idle").intervals.push_back(tail);
    auto run = assets.moves.at("idle");
    run.name = "RunForward";
    assets.moves.emplace(run.name, run);
    assets.rules.moves.emplace(run.name, MoveRules{});
    SimulationWorld world(assets, level);
    world.control({WorldControlKind::crouch_enabled, 1});
    world.press(1, ActionKey::crouch);
    CHECK(world.state().control.crouching);
    auto state = world.state();
    force_actor_move(assets, state.actors[0].movement, "RunForward", false, 0);
    world.restore(state);
    world.tick();
    CHECK(world.state().control.crouching && world.state().control.crouch_animation == "RunForward");
}

void crouch_is_predicted_timed_cancelled_and_restored() {
    auto [assets, level] = scripted_world_fixture();
    auto standing = assets.moves.at("idle"); standing.name = "Stand";
    assets.moves.emplace("Stand", standing); assets.rules.moves.emplace("Stand", MoveRules{});
    level.runners[0].authored.attributes["Animation"] = "Stand|0";
    WorldAuthority authority(assets, level, {}, 71);
    WorldPrediction prediction(assets, level, {}, 71);
    const auto policy = authority.control({WorldControlKind::crouch_enabled, 1});
    CHECK(prediction.accept(policy));
    auto command = prediction.press(ActionKey::crouch);
    CHECK(read_input_command(write_input_command(command)) == command);
    CHECK(authority.submit(command) == InputAdmission::accepted);
    for (unsigned tick = 0; tick < 15; ++tick) { authority.advance(); CHECK(prediction.advance()); }
    CHECK(authority.world().state().control.crouching);
    CHECK(prediction.predicted().state() == authority.world().state());
    SimulationWorld restored(assets, level);
    restored.restore(read_world_checkpoint(save_world_checkpoint(authority.world().state())));
    CHECK(restored.state() == authority.world().state());
    for (unsigned tick = 15; tick < 58; ++tick) { authority.advance(); restored.tick(); }
    CHECK(!authority.world().state().control.crouching && authority.world().state() == restored.state());
    CHECK(prediction.receive(authority.frame(0)) == Reconciliation::advanced);
    command = prediction.press(ActionKey::crouch);
    CHECK(authority.submit(command) == InputAdmission::accepted);
    authority.advance();
    CHECK(!authority.world().state().control.crouching);
    for (unsigned tick = 59; tick < 147; ++tick) authority.advance();
    CHECK(prediction.receive(authority.frame(58)) == Reconciliation::advanced);
    command = prediction.press(ActionKey::crouch);
    CHECK(authority.submit(command) == InputAdmission::accepted);
    authority.advance();
    CHECK(authority.world().state().control.crouching);
    CHECK(authority.submit({71, command.sequence + 1, authority.world().state().tick, ActionKey::up}) == InputAdmission::accepted);
    authority.advance();
    CHECK(!authority.world().state().control.crouching);
}

void scripted_presentation_is_checkpointed_ordered_and_uses_gameplay_time() {
    auto [assets, level] = scripted_world_fixture();
    const auto append = [&](RunnerKind kind, std::string name, AuthoredElement element = {}) {
        LevelRunnerDefinition runner; runner.id = static_cast<EntityId>(level.runners.size()); runner.kind = kind;
        runner.name = std::move(name); runner.authored = std::move(element); level.runners.push_back(std::move(runner));
        return static_cast<EntityId>(level.runners.size() - 1);
    };
    const auto image = append(RunnerKind::image, "glass", authored("Image", {{"Type", "2"}}));
    const auto animation = append(RunnerKind::animation, "birds");
    const auto particle = append(RunnerKind::particle, "shards");
    const auto trigger = append(RunnerKind::trigger, "Effects", authored("Trigger", {{"Width", "1"}, {"Height", "1"}}));
    level.runners[trigger].trigger_program = authored("TriggerProgram", {}, {
        authored("Loop", {}, {authored("Events", {}, {authored("OnStartGame")}), authored("Actions", {}, {
            authored("Execute"), authored("Sound", {{"Name", "glass_break"}}),
            authored("MessageOnScreen", {{"Text", "Test"}, {"Frames", "60"}, {"In", "1"}})})})});
    SimulationWorld world(assets, level);
    CHECK(!world.state().runners[image].enabled && world.state().presentation_sequence == 4);
    CHECK(world.state().runners[animation].effect_sequence == 1 && world.state().runners[particle].effect_sequence == 2);
    CHECK(world.state().presentation.size() == 2 && world.state().presentation.back().notice.parameters.at("Frames") == "60");
    for (unsigned tick = 0; tick < 10; ++tick) world.tick();
    world.control({WorldControlKind::pause, 1});
    for (unsigned tick = 0; tick < 20; ++tick) world.tick();
    CHECK(world.state().tick == 30 && world.state().control.paused_ticks == 20 && world.state().presentation.front().tick == 0);
    auto checkpoint = read_world_checkpoint(save_world_checkpoint(world.state()));
    SimulationWorld restored(assets, level); restored.restore(checkpoint);
    CHECK(restored.state() == world.state());
    auto invalid = checkpoint; invalid.presentation.back().sequence = invalid.presentation.front().sequence;
    CHECK(rejects([&] { restored.restore(invalid); }));
    invalid = checkpoint; invalid.runners[image].effect_sequence = 1;
    CHECK(rejects([&] { restored.restore(invalid); }));
    world.control({WorldControlKind::pause, 0}); restored.control({WorldControlKind::pause, 0});
    for (unsigned tick = 0; tick < 610; ++tick) { world.tick(); restored.tick(); CHECK(world.state() == restored.state()); }
    CHECK(world.state().presentation.empty() && world.state().runners[animation].effect_sequence == 1);
}

void slide_keeps_its_actor_filter_when_follow_ai_is_empty() {
    for (const auto value : {"", "0", "1"}) {
        auto [assets, level] = scripted_world_fixture();
        LevelRunnerDefinition slide;
        slide.id = 1;
        slide.kind = RunnerKind::trigger;
        slide.name = "TriggerSlide";
        slide.position = {2000, 2000, 0};
        slide.trigger_program = authored("TriggerProgram", {}, {
            authored("Init", {}, {authored("SetVariable", {{"Name", "FollowAI"}, {"Value", value}})}),
            authored("Loop", {}, {authored("Events", {}, {authored("OnStartGame")}),
                authored("Actions", {}, {authored("SetVariable", {{"Name", "$AI"}, {"Value", "_FollowAI"}})})})});
        level.runners.push_back(slide);
        SimulationWorld world(assets, level, {});
        world.tick();
        CHECK(script_integer(world.state().triggers.at(1).variables.at("_$AI").scalar) == (*value ? *value - '0' : -1));
    }
}

void a_missing_local_spawn_withdraws_the_model_and_continues_the_script() {
    auto [assets, level] = scripted_world_fixture();
    auto hunter = level.models[0]; hunter.attributes["Name"] = "Hunter"; hunter.attributes["AI"] = "1"; hunter.attributes["Type"] = "0";
    level.models.push_back(hunter);
    level.objects.push_back({1, 0, "other", {}, {}});
    auto remote = level.runners[0]; remote.id = 1; remote.object = 1; remote.name = "Respawn";
    level.runners.push_back(remote);
    const auto actions = [](std::string model, std::string spawn) {
        return authored("TriggerProgram", {}, {authored("Init", {}, {authored("SetVariable", {{"Name", "Flag"}, {"Value", "0"}})}),
            authored("Loop", {}, {authored("Events", {}, {authored("OnStartGame")}), authored("Actions", {}, {authored("SetTimer", {{"Frames", "3"}})})}),
            authored("Loop", {}, {authored("Events", {}, {authored("Timeout")}), authored("Actions", {}, {
                authored("Spawn", {{"Model", std::move(model)}, {"Spawn", std::move(spawn)}}), authored("SetVariable", {{"Name", "Flag"}, {"Value", "1"}})})})});
    };
    LevelRunnerDefinition trigger; trigger.id = 2; trigger.kind = RunnerKind::trigger; trigger.position = {2000, 2000, 0};
    trigger.trigger_program = actions("Hunter", "Respawn");
    level.runners.push_back(trigger);
    for (const auto suppressed : {false, true}) {
        WorldOptions options; options.suppress_pursuer = suppressed;
        SimulationWorld world(assets, level, options);
        CHECK(world.state().actors[1].movement.enabled != suppressed);
        unsigned diagnostics{};
        for (unsigned tick = 0; tick < 10; ++tick) {
            world.tick();
            diagnostics += static_cast<unsigned>(std::ranges::count_if(world.notices(), [](const auto& notice) {
                return notice.kind == WorldNoticeKind::diagnostic && notice.text == "Missing local scripted spawn: Respawn" && notice.actor == 2;
            }));
        }
        const auto& absent = world.state().actors[1];
        CHECK(diagnostics == 1 && !absent.movement.enabled && !absent.visible && absent.release_tick == std::numeric_limits<std::uint64_t>::max());
        CHECK(script_integer(world.state().triggers.at(2).variables.at("_Flag").scalar) == 1);
        CHECK(world.state().actors[0].movement.enabled && world.state().outcome == WorldOutcome::running);
        SimulationWorld restored(assets, level, options);
        restored.restore(read_world_checkpoint(save_world_checkpoint(world.state())));
        for (unsigned tick = 0; tick < 10; ++tick) { world.tick(); restored.tick(); }
        CHECK(restored.state() == world.state() && !world.state().actors[1].movement.enabled);
    }
    level.runners.back().trigger_program = actions("Hunter", "DefaultSpawn");
    SimulationWorld present(assets, level);
    for (unsigned tick = 0; tick < 10; ++tick) present.tick();
    CHECK(present.state().actors[1].movement.enabled && present.state().actors[1].visible);
    level.runners.back().trigger_program = actions("Player", "Respawn");
    SimulationWorld invalid(assets, level);
    CHECK(rejects([&] { for (unsigned tick = 0; tick < 10; ++tick) invalid.tick(); }));
}

void npc_charge_notices_are_not_level_runner_executions() {
    auto [assets, level] = scripted_world_fixture();
    auto hunter = level.models[0]; hunter.attributes["Name"] = "Hunter"; hunter.attributes["AI"] = "1";
    hunter.attributes["Type"] = "0"; hunter.attributes["Murders"] = "Player";
    level.models.push_back(hunter);
    SimulationWorld world(assets, level);
    world.tick();
    const auto charge = std::ranges::find_if(world.state().presentation, [](const auto& event) { return event.notice.text == "taser-charge"; });
    CHECK(charge != world.state().presentation.end() && charge->notice.actor == 2 && charge->notice.value == 1 && !charge->notice.runner);
    SimulationWorld restored(assets, level); restored.restore(read_world_checkpoint(save_world_checkpoint(world.state())));
    CHECK(restored.state() == world.state());
}

void coin_spawns_respect_authored_budget_groups_and_server_chance() {
    auto [assets, level] = scripted_world_fixture();
    level.coin_budget = 30;
    for (unsigned group = 1; group <= 3; ++group) for (unsigned index = 0; index < 5; ++index) {
        LevelRunnerDefinition coin;
        coin.id = static_cast<EntityId>(level.runners.size()); coin.kind = RunnerKind::item;
        coin.position = {1000.f + index * 100.f, -100, 0};
        coin.authored = authored("Item", {{"Type", "1"}, {"Score", "10"}, {"GroupId", std::to_string(group)}});
        level.runners.push_back(coin);
    }
    std::set<std::vector<EntityId>> layouts;
    for (unsigned seed = 1; seed <= 20; ++seed) {
        WorldOptions options; options.seed = seed;
        SimulationWorld world(assets, level, options), replay(assets, level, options);
        CHECK(world.state() == replay.state());
        std::vector<EntityId> chosen; std::set<int> groups;
        for (const auto& runner : level.runners) if (runner.kind == RunnerKind::item && world.state().runners[runner.id].enabled) {
            chosen.push_back(runner.id); groups.insert(runner.authored.integer("GroupId"));
        }
        CHECK(chosen.size() == 3 && groups.size() == 3); layouts.insert(chosen);
    }
    CHECK(layouts.size() > 1);
    WorldOptions disabled; disabled.coin_spawn_chance = 0;
    SimulationWorld empty(assets, level, disabled);
    for (const auto& runner : level.runners) if (runner.kind == RunnerKind::item) CHECK(!empty.state().runners[runner.id].enabled);
    disabled.coin_spawn_chance = 2;
    CHECK(rejects([&] { SimulationWorld invalid(assets, level, disabled); }));
}

void trick_contact_keeps_the_authored_position_and_activation_window() {
    auto [assets, level] = scripted_world_fixture();
    LevelRunnerDefinition trick; trick.id = 1; trick.kind = RunnerKind::area; trick.name = "TrickTest";
    trick.position = {100, -200, 0};
    trick.authored = authored("Area", {{"Type", "Trick"}, {"Width", "100"}, {"Height", "200"}});
    level.runners.push_back(trick); level.quad_order = {1};
    for (float x = 0; x <= 220; x += 5) {
        auto runners = create_runner_states(level); auto actor = create_actor(assets, 1, "Player");
        position_skeleton(assets.skeleton, actor.skeleton, {x, 0, 0});
        SimulationRandom random; std::vector<MovementNotice> notices;
        MovementEnvironment environment{assets, level, runners, random, notices};
        collide_actor(environment, actor);
        CHECK(runners[1].position == trick.position && runners[1].width == 100 && !runners[1].expanded);
        if (x < 100 || x > 200) CHECK(actor.active_areas.empty());
    }
}

void world_timers_delayed_actions_and_restoration() {
    auto [assets, level] = scripted_world_fixture();
    LevelRunnerDefinition trigger;
    trigger.id = 1; trigger.kind = RunnerKind::trigger; trigger.name = "Timer";
    trigger.authored = authored("Trigger", {{"Width", "10"}, {"Height", "10"}});
    trigger.position = {1000, 1000, 0};
    trigger.trigger_program = authored("TriggerProgram", {}, {
        authored("Init", {}, {authored("SetVariable", {{"Name", "Flag"}, {"Value", "0"}})}),
        authored("Loop", {}, {
            authored("Events", {}, {authored("OnStartGame")}),
            authored("Conditions", {}, {authored("Equal", {{"Value1", "?getModel[Player].AI"}, {"Value2", "0"}})}),
            authored("Actions", {}, {authored("Wait", {{"Frames", "2"}}),
                authored("SetVariable", {{"Name", "Flag"}, {"Value", "1"}}),
                authored("SetTimer", {{"Frames", "2"}}),
                authored("SetVariable", {{"Name", "$Active"}, {"Value", "0"}})})}),
        authored("Loop", {}, {authored("Events", {}, {authored("Timeout")}),
            authored("Actions", {}, {authored("SetVariable", {{"Name", "Flag"}, {"Value", "2"}})})})});
    level.runners.push_back(trigger);
    level.quad_order = {1};
    SimulationWorld uninterrupted(assets, level);
    CHECK(uninterrupted.state().delayed_jobs.size() == 1);
    uninterrupted.tick();
    const auto checkpoint = uninterrupted.state();
    CHECK(script_integer(checkpoint.triggers.at(1).variables.at("_Flag").scalar) == 0);
    SimulationWorld restored(assets, level);
    restored.tick(); restored.tick();
    const auto bytes = save_world_checkpoint(checkpoint);
    const auto packed = encode_checkpoint_delta(bytes);
    CHECK(decode_checkpoint_delta(packed) == bytes);
    restored.restore(read_world_checkpoint(bytes));
    auto invalid = checkpoint;
    invalid.actors[0].movement.horizontal.platform = 100;
    CHECK(rejects([&] { restored.restore(invalid); }));
    CHECK(restored.state() == checkpoint);
    CHECK(rejects([&] { read_world_checkpoint(std::span(bytes).first(bytes.size() - 1)); }));
    auto damaged = packed;
    damaged.back() ^= 1;
    CHECK(rejects([&] { decode_checkpoint_delta(damaged); }));
    CHECK(rejects([&] { decode_checkpoint_delta(packed, bytes); }));
    for (int tick = 0; tick < 8; ++tick) {
        uninterrupted.tick(); restored.tick();
        CHECK(uninterrupted.state() == restored.state());
        CHECK(uninterrupted.notices() == restored.notices());
    }
    CHECK(script_integer(uninterrupted.state().triggers.at(1).variables.at("_Flag").scalar) == 2);
    CHECK(!uninterrupted.state().triggers.at(1).timer);
    CHECK(uninterrupted.state().delayed_jobs.empty());
    CHECK(uninterrupted.state().outcome == WorldOutcome::running);
}


struct HitFixture {
    SimulationAssets assets;
    LevelAssets level;
};

HitFixture hit_fixture(std::string_view animation, Vector3 feet, bool reverse = false) {
    HitFixture fixture;
    auto& assets = fixture.assets;
    const std::pair<const char*, Vector3> nodes[]{{"NPivot", {0, -90, 0}}, {"COM", {0, -100, 0}}, {"DetectorH", {}},
        {"DetectorV", {60, -90, 0}}, {"Camera", {}}, {"NToe_1", {0, 10, 0}}, {"NToe_2", {0, 10, 0}},
        {"NHeel_1", {}}, {"NHeel_2", {}}};
    AnimationFrame pose;
    for (const auto& [name, offset] : nodes) {
        NodeDefinition node;
        node.name = name; node.mass = 1; node.position = offset;
        node.collidable = node.name == "COM" || node.name == "NToe_1";
        assets.skeleton.nodes.push_back(node);
        pose.push_back(offset);
    }
    EdgeDefinition body;
    body.first = assets.skeleton.require("COM"); body.second = assets.skeleton.require("NToe_1");
    body.length = 110; body.collidable = true;
    assets.skeleton.edges.push_back(body);
    assets.clips.emplace("pose.bin", AnimationClip{std::vector<AnimationFrame>(31, pose)});
    const auto move = [&](std::string name, unsigned type, std::string pivot, unsigned last, std::optional<Vector3> velocity = {}, Vector3 gravity = {}) {
        MoveDefinition definition;
        definition.name = name; definition.file_name = "pose.bin"; definition.pivot_node = std::move(pivot);
        definition.type = type; definition.end_frame = last; definition.binding = velocity.has_value();
        definition.mirror = false; definition.velocity = velocity.value_or(Vector3{}); definition.gravity = gravity;
        assets.moves.emplace(name, definition);
        auto& rules = assets.rules.moves[name];
        rules.detector_horizontal = 20; rules.detector_vertical = 60;
    };
    const auto react = [&](std::string target, int first) {
        Reaction reaction; reaction.move = std::move(target); reaction.first_frame = first;
        assets.rules.reactions.push_back(reaction);
        return static_cast<ReactionId>(assets.rules.reactions.size() - 1);
    };
    const auto when = [&](std::string source, int first, int last, MovementEvent kind, ReactionId reaction) {
        MovementInterval interval; interval.first = first; interval.last = last;
        MovementEventRule rule; rule.event = kind; rule.reactions = {reaction};
        interval.events.push_back(rule);
        assets.rules.moves.at(source).intervals.push_back(interval);
    };
    const auto guard = [&](std::string source) {
        MovementInterval interval; interval.last = 100; interval.safe_horizontal = true;
        assets.rules.moves.at(source).intervals.push_back(interval);
    };
    move("Fly", 2, "COM", 30, Vector3{30, -18, 0}, {0, 2.5f, 0});
    move("FlyObjectCollision", 2, "COM", 28, Vector3{30, -18, 0}, {0, 2.5f, 0});
    move("FlyPanic", 2, "COM", 12, Vector3{30, -30, 0}, {0, 8, 0});
    move("FlyPanicReverse", 2, "COM", 12, Vector3{30, -30, 0}, {0, 8, 0});
    move("MissedTrick", 3, "DetectorH", 12);
    move("WallRunLanding", 2, "DetectorH", 30);
    move("RunForward", 1, "DetectorH", 16, Vector3{30, 0, 0});
    move("RunFastFromRun", 1, "DetectorH", 16, Vector3{30, 0, 0});
    move("RunFast", 1, "DetectorH", 16, Vector3{60, 0, 0});
    move("SideFlipStart", 3, "DetectorH", 16, Vector3{30, 0, 0});
    move("SlopeRun", 1, "DetectorH", 16, Vector3{30, -15, 0});
    move("SlopeSlide", 1, "DetectorH", 16, Vector3{30, 15, 0});
    move("FlyObjectCollisionLanding", 1, "DetectorH", 24);
    move("SlopeLandingLow", 1, "DetectorH", 15);
    move("SlopeSlideLanding", 1, "DetectorH", 30);
    const auto hit = react("FlyObjectCollision", 1), panic = react("FlyPanic", 1), landing = react("FlyObjectCollisionLanding", 8),
        run = react("RunForward", 1), climb = react("SlopeRun", 1), slide = react("SlopeSlide", 1);
    react("SlopeLandingLow", 2); react("SlopeSlideLanding", 25);
    for (const auto index : {landing, run, climb, slide}) assets.rules.reactions[index].safe_horizontal = true;
    assets.rules.reactions.at(hit).priority = 0;
    assets.rules.reactions.at(hit + 6).safe_horizontal = assets.rules.reactions.at(hit + 7).safe_horizontal = true;
    when("FlyObjectCollision", 1, 55, MovementEvent::end, panic);
    when("FlyObjectCollision", 0, 55, MovementEvent::horizontal_detector, landing);
    when("FlyPanic", 0, 11, MovementEvent::end, panic);
    when("FlyObjectCollisionLanding", 1, 23, MovementEvent::end, run);
    when("SlopeLandingLow", 0, 14, MovementEvent::end, climb);
    when("SlopeSlideLanding", 0, 29, MovementEvent::end, slide);
    when("RunForward", 0, 15, MovementEvent::end, run);
    when("SlopeRun", 0, 15, MovementEvent::end, climb);
    when("SlopeSlide", 0, 15, MovementEvent::end, slide);
    for (const auto& name : {"RunForward", "RunFastFromRun", "RunFast", "SideFlipStart",
                             "SlopeRun", "SlopeSlide", "WallRunLanding"}) guard(name);
    auto& level = fixture.level;
    level.level = "hit-response";
    level.objects.push_back({0, {}, "test", {}, {}});
    level.models.push_back(authored("Model", {{"Name", "Player"}, {"Type", "1"}, {"AI", "0"}, {"BirthSpawn", "DefaultSpawn"}}));
    LevelRunnerDefinition spawn;
    spawn.kind = RunnerKind::spawn; spawn.name = "DefaultSpawn"; spawn.position = feet - Vector3{0, 90, 0};
    spawn.authored = authored("Spawn", {{"Animation", std::string(animation) + "|0|" + (reverse ? "1" : "0")}});
    level.runners.push_back(spawn);
    return fixture;
}

EntityId add_surface(HitFixture& fixture, Vector3 left, float width, float rise) {
    LevelRunnerDefinition surface;
    surface.id = static_cast<EntityId>(fixture.level.runners.size());
    surface.kind = rise == 0 ? RunnerKind::platform : RunnerKind::trapezoid;
    surface.position = left;
    const auto number = [](float value) { return std::to_string(static_cast<int>(value)); };
    surface.authored = rise == 0
        ? authored("Platform", {{"Width", number(width)}, {"Height", "500"}})
        : authored("Trapezoid", {{"Width", number(width)}, {"Height", number(500 + std::max(-rise, 0.f))},
            {"Height1", number(500 + std::max(rise, 0.f))}, {"Type", rise > 0 ? "1" : "2"}});
    fixture.level.runners.push_back(surface);
    fixture.level.quad_order.push_back(surface.id);
    return surface.id;
}

void contact_classification_preserves_sweeps_and_boundaries() {
    const auto box = rectangle_geometry({}, 10, 10);
    const auto check = [&](Segment now, Segment before, unsigned type, int side, bool inside) {
        DetectorState detector;
        detector.current = now;
        detector.previous = detector.perpendicular = before;
        const auto contact = detector_affiliation(box, detector, {});
        CHECK(contact.type == type && contact.hits == inside);
        CHECK(detector_side(box, detector, contact, DetectorType::vertical, -1) == side);
    };
    DetectorState stationary;
    DetectorAffiliation tied;
    tied.type = 2;
    tied.end_path = {{{-1, 0, 0}, 3}, {{1, 0, 0}, 1}};
    CHECK(detector_side(box, stationary, tied, DetectorType::vertical, 1) == 1);
    std::ranges::reverse(tied.end_path);
    CHECK(detector_side(box, stationary, tied, DetectorType::vertical, 1) == 3);
    const Segment interior{{2, 5, 0}, {8, 5, 0}};
    const Segment spanning{{-1, 5, 0}, {11, 5, 0}};
    check(interior, {{2, -2, 0}, {8, -2, 0}}, 1, 0, true);
    check(interior, spanning, 1, 1, true);
    check(interior, {{2, 5, 0}, {8, -2, 0}}, 2, 0, true);
    check(interior, {{2, 12, 0}, {8, 5, 0}}, 3, 2, true);
    check(spanning, spanning, 4, 1, false);
    const Segment corner{{0, 0, 0}, {-2, -2, 0}};
    const Segment partial{{-2, -2, 0}, {0, 0, 0}};
    check(corner, corner, 5, 3, true);
    check(partial, partial, 6, 3, true);
    const Segment outside{{-5, 4, 0}, {-1, 4, 0}};
    check(outside, outside, 0, -1, false);
    const auto slide = push_from_quad(box, {{8, 2, 9}, {2, -2, 11}});
    CHECK(slide && slide->end == Vector3{5, 0, 0} && slide->start == Vector3{7.6f, 0, 0});
}

void contact_protection_prioritizes_reaction_then_windows_then_sensor() {
    auto fixture = hit_fixture("RunForward", {});
    const auto floor = add_surface(fixture, {-100, 0, 0}, 200, 0);
    auto& assets = fixture.assets;
    auto& windows = assets.rules.moves.at("RunForward").intervals;
    auto runners = create_runner_states(fixture.level);
    SimulationRandom random{};
    std::vector<MovementNotice> notices;
    MovementEnvironment env{assets, fixture.level, runners, random, notices, {}, {}, {}, {}};
    const auto survives = [&](std::optional<bool> override_floor, bool previous, bool same_move = true) {
        Reaction rule;
        rule.move = same_move ? "RunForward" : "Fly";
        rule.safe_horizontal = override_floor;
        assets.rules.reactions.push_back(rule);
        auto actor = create_actor(assets, 1, "Player");
        force_actor_move(assets, actor, "RunForward");
        actor.horizontal.safe = previous;
        actor.playing_reaction = static_cast<ReactionId>(assets.rules.reactions.size() - 1);
        collide_actor(env, actor);
        CHECK(actor.horizontal.platform == floor);
        return !actor.dead;
    };
    windows.clear();
    CHECK(survives({}, true));
    CHECK(!survives({}, false));
    MovementInterval denied;
    denied.last = 20;
    denied.safe_horizontal = false;
    windows.push_back(denied);
    CHECK(!survives({}, true));
    CHECK(survives(true, false));
    auto granted = denied;
    granted.safe_horizontal = true;
    windows.push_back(granted);
    CHECK(survives({}, false));
    CHECK(!survives(false, true));
    CHECK(survives(false, false, false));
    std::ranges::reverse(windows);
    CHECK(survives({}, false));
}

void bound_reversal_preserves_world_velocity_and_consumed_samples() {
    const auto rig = simple_skeleton();
    auto state = create_skeleton(rig);
    auto move = simple_move();
    move.type = 2;
    move.binding = true;
    move.velocity = {4, -2, 1};
    move.gravity = {1, 3, 0};
    const AnimationClip clip{{{{0, 0, 0}, {2, 1, 0}}, {{0, 0, 0}, {4, 1, 0}}}};
    MovePlaybackState playback;
    start_move(rig, state, playback, move, clip);
    CHECK(step_move(rig, state, playback, move));
    const auto consumed = playback.buffer.front();
    const auto future = playback.buffer.back();
    const Vector3 shift{2, 3, 4};
    translate_move(state, playback, shift);
    CHECK(playback.buffer.front() == consumed);
    CHECK(playback.buffer.back()[1] == future[1] + shift);
    const auto origin = playback.target_path[0];
    const auto speed = playback.velocities[0];
    start_move(rig, state, playback, move, clip, true);
    CHECK(playback.direction == -1);
    CHECK(playback.target_path.front() == origin + speed);
    CHECK(playback.velocities.front() == speed + move.gravity);
    CHECK(step_move(rig, state, playback, move, .1f));
    CHECK(playback.buffer.size() == 1 && playback.animation_frame == 1);
}

void set_struck_toe(HitFixture& fixture, Vector3 position) {
    auto clip = fixture.assets.clips.at("pose.bin");
    for (auto& frame : clip.frames) {
        frame[fixture.assets.skeleton.require("NToe_1")] = position;
        frame[fixture.assets.skeleton.require("DetectorH")] = {20, 20, 0};
    }
    fixture.assets.clips.emplace("struck.bin", std::move(clip));
    fixture.assets.moves.at("FlyObjectCollision").file_name = "struck.bin";
}

const ActorMovementState& controlled(const SimulationWorld& world) {
    return world.state().actors.at(world.controlled_actor() - 1).movement;
}

Vector3 center(const HitFixture& fixture, const SimulationWorld& world) {
    return controlled(world).skeleton.nodes[fixture.assets.skeleton.require("COM")].current;
}

void struck_fall_continues_until_a_real_surface() {
    const auto fixture = hit_fixture("Fly", {0, 0, 0});
    SimulationWorld world(fixture.assets, fixture.level);
    for (unsigned tick = 0; tick < 24; ++tick) world.tick();
    world.control({WorldControlKind::hit});
    CHECK(controlled(world).playback.move == "FlyObjectCollision");
    auto previous = center(fixture, world);
    unsigned panic{};
    for (unsigned tick = 0; tick < 600; ++tick) {
        if (tick == 200 || tick == 203) world.control({WorldControlKind::hit});
        world.tick();
        const auto position = center(fixture, world);
        CHECK(controlled(world).playback.playing && !controlled(world).dead && !controlled(world).horizontal.platform);
        CHECK(position.x > previous.x);
        if (tick > 30) CHECK(position.y > previous.y);
        panic += controlled(world).playback.move == "FlyPanic";
        previous = position;
    }
    CHECK(panic > 300 && world.state().outcome == WorldOutcome::running);

    auto floor = fixture;
    add_surface(floor, {-1000, 1500, 0}, 9000, 0);
    SimulationWorld landing(floor.assets, floor.level);
    landing.control({WorldControlKind::hit});
    for (unsigned tick = 0; tick < 600 && !controlled(landing).dead; ++tick) landing.tick();
    CHECK(controlled(landing).dead && center(floor, landing).y > 1200);

    auto near_floor = hit_fixture("Fly", {0, 0, 0});
    add_surface(near_floor, {-1000, 150, 0}, 9000, 0);
    set_struck_toe(near_floor, {0, -20, 0});
    SimulationWorld recovered(near_floor.assets, near_floor.level);
    recovered.control({WorldControlKind::hit});
    bool landed{};
    for (unsigned tick = 0; tick < 300; ++tick) { recovered.tick(); landed |= controlled(recovered).playback.move == "FlyObjectCollisionLanding"; }
    CHECK(landed && !controlled(recovered).dead && controlled(recovered).playback.move == "RunForward");
}

void falls_without_an_authored_continuation_keep_falling() {
    for (const auto& name : {"FlyPanicReverse", "MissedTrick"}) {
        const auto fixture = hit_fixture(name, {0, 0, 0});
        SimulationWorld world(fixture.assets, fixture.level);
        for (unsigned tick = 0; tick < 100; ++tick) world.tick();
        auto previous = center(fixture, world);
        for (unsigned tick = 0; tick < 200; ++tick) {
            world.tick();
            const auto position = center(fixture, world);
            CHECK(controlled(world).playback.playing && position.y > previous.y);
            previous = position;
        }
        CHECK(controlled(world).playback.move == (name == std::string_view("MissedTrick") ? "FlyPanic" : name));
    }
}

void hits_during_unbound_landings_keep_server_and_prediction_running() {
    auto fixture = hit_fixture("WallRunLanding", {0, 0, 0});
    set_struck_toe(fixture, {0, -20, 0});
    add_surface(fixture, {-1000, 0, 0}, 9000, 0);
    WorldAuthority authority(fixture.assets, fixture.level, {}, 5);
    WorldPrediction prediction(fixture.assets, fixture.level, {}, 5);
    for (unsigned tick = 0; tick < 12; ++tick) { authority.advance(); CHECK(prediction.advance()); }
    CHECK(controlled(authority.world()).playback.target_path.empty() && controlled(authority.world()).playback.previous_type == 2);
    const auto hit = authority.control({WorldControlKind::hit});
    CHECK(prediction.accept(hit));
    bool landed{};
    for (unsigned tick = 0; tick < 240; ++tick) {
        authority.advance(); CHECK(prediction.advance());
        if (tick % 20 == 0) CHECK(prediction.receive(authority.frame(prediction.confirmed().state().tick)) == Reconciliation::advanced);
        landed |= controlled(authority.world()).playback.move == "FlyObjectCollisionLanding";
    }
    CHECK(prediction.predicted().state() == authority.world().state());
    CHECK(landed && !controlled(authority.world()).dead && controlled(authority.world()).playback.move == "RunForward");
    CHECK(prediction.receive(authority.frame(prediction.confirmed().state().tick)) == Reconciliation::advanced);
    CHECK(prediction.confirmed().state() == authority.world().state());
}

void slope_hits_slow_the_runner_and_restore_the_original_pace() {
    for (const auto uphill : {true, false}) for (const auto reverse : {false, true}) {
        auto fixture = hit_fixture(uphill ? "SlopeRun" : "SlopeSlide", {0, 0, 0}, reverse);
        const auto rise = (uphill ? 1.f : -1.f) * (reverse ? -1.f : 1.f) * 10000;
        add_surface(fixture, {-10000, rise / 2, 0}, 20000, rise);
        SimulationWorld free(fixture.assets, fixture.level);
        for (unsigned tick = 0; tick < 12; ++tick) free.tick();
        CHECK(controlled(free).horizontal.platform.has_value() && !controlled(free).dead);
        WorldAuthority authority(fixture.assets, fixture.level, {}, 6);
        WorldPrediction prediction(fixture.assets, fixture.level, {}, 6);
        for (unsigned tick = 0; tick < 12; ++tick) { authority.advance(); CHECK(prediction.advance()); }
        const auto travel = [&](SimulationWorld& world, unsigned ticks) {
            const auto start = center(fixture, world);
            for (unsigned tick = 0; tick < ticks; ++tick) world.tick();
            return std::abs(center(fixture, world).x - start.x);
        };
        const auto normal = travel(free, 60);
        CHECK(prediction.receive(authority.frame(0)) == Reconciliation::advanced);
        const auto directive = authority.control({WorldControlKind::hit});
        CHECK(prediction.accept(directive));
        const auto& world = authority.world();
        const auto origin = center(fixture, world);
        for (unsigned tick = 0; tick < 60; ++tick) { authority.advance(); CHECK(prediction.advance()); }
        const auto slowed = std::abs(center(fixture, world).x - origin.x);
        CHECK(slowed > normal * .3f && slowed < normal * .5f);
        CHECK(!controlled(world).dead && controlled(world).horizontal.platform && controlled(world).slope_slowdown == slope_slowdown_ticks - 60);
        CHECK(prediction.predicted().state() == world.state());
        SimulationWorld restored(fixture.assets, fixture.level);
        restored.restore(read_world_checkpoint(save_world_checkpoint(world.state())));
        auto invalid = world.state();
        invalid.actors[0].movement.slope_slowdown = slope_slowdown_ticks + 1;
        CHECK(rejects([&] { restored.restore(invalid); }));
        for (unsigned tick = 0; tick < 90; ++tick) { authority.advance(); restored.tick(); }
        CHECK(restored.state() == world.state() && controlled(world).slope_slowdown == 0);
        CHECK(std::abs(travel(restored, 60) - normal) < 2);
        CHECK(!controlled(restored).dead && restored.state().outcome == WorldOutcome::running);
    }
}

void repeated_slope_hits_refresh_and_pause_holds_the_slowdown() {
    auto fixture = hit_fixture("SlopeRun", {0, 0, 0});
    add_surface(fixture, {-10000, 5000, 0}, 20000, 10000);
    SimulationWorld world(fixture.assets, fixture.level);
    for (unsigned tick = 0; tick < 12; ++tick) world.tick();
    world.control({WorldControlKind::hit});
    for (unsigned tick = 0; tick < 40; ++tick) world.tick();
    world.control({WorldControlKind::hit});
    CHECK(controlled(world).slope_slowdown == slope_slowdown_ticks);
    for (unsigned tick = 0; tick < 10; ++tick) world.tick();
    world.control({WorldControlKind::pause, 1});
    for (unsigned tick = 0; tick < 300; ++tick) world.tick();
    CHECK(controlled(world).slope_slowdown == slope_slowdown_ticks - 10);
    world.control({WorldControlKind::pause, 0});
    for (unsigned tick = 0; tick < slope_slowdown_ticks - 10; ++tick) world.tick();
    CHECK(controlled(world).slope_slowdown == 0 && !controlled(world).dead);
    world.control({WorldControlKind::hit});
    world.control({WorldControlKind::caught});
    CHECK(controlled(world).slope_slowdown == 0 && world.state().outcome == WorldOutcome::captured);
    SimulationWorld restarted(fixture.assets, fixture.level);
    CHECK(controlled(restarted).slope_slowdown == 0);
}

void infection_changes_sprint_entry_but_preserves_full_sprint() {
    for (const auto name : {"RunForward", "SideFlipStart", "RunFastFromRun", "RunFast"}) {
        auto flat = hit_fixture(name, {0, 0, 0});
        add_surface(flat, {-1000, 0, 0}, 9000, 0);
        for (const float rate : {.9f, 1.f, 1.2f}) {
            SimulationWorld world(flat.assets, flat.level);
            world.control({WorldControlKind::speed_bonus, rate - 1.f});
            for (int tick = 0; tick < 12; ++tick) world.tick();
            const auto x = center(flat, world).x;
            for (int tick = 0; tick < 10; ++tick) world.tick();
            CHECK(controlled(world).playback.move == name);
            const auto expected = std::string_view(name) == "RunFast" ? 200.f
                : 100.f * (std::string_view(name) == "RunForward" ? rate : std::clamp(rate, .95f, 1.1f));
            CHECK(std::abs(center(flat, world).x - x - expected) < .01f);
            world.control({WorldControlKind::speed_bonus, 0.f});
            world.tick();
            CHECK(world.state().control.speed_applied == 1.f);
        }
    }
}

void fractional_running_keeps_travel_across_clip_boundaries() {
    auto flat = hit_fixture("RunForward", {0, 0, 0});
    add_surface(flat, {-1000, 0, 0}, 20000, 0);
    for (const float rate : {.9f, 1.01f, 1.05f, 1.1f, 1.2f}) {
        SimulationWorld world(flat.assets, flat.level);
        world.control({WorldControlKind::speed_bonus, rate - 1.f});
        for (int tick = 0; tick < 48; ++tick) world.tick();
        unsigned loops{};
        for (int tick = 0; tick < 480; ++tick) {
            const auto before = center(flat, world).x;
            const auto frame = controlled(world).playback.animation_frame;
            world.tick();
            const auto& actor = controlled(world);
            CHECK(actor.playback.move == "RunForward");
            CHECK(std::abs(center(flat, world).x - before - 10.f * rate) < .01f);
            if (actor.playback.animation_frame < frame) ++loops;
        }
        CHECK(loops >= 8);
    }
}

void running_animation_and_travel_use_the_same_rate() {
    auto flat = hit_fixture("RunForward", {0, 0, 0});
    add_surface(flat, {-1000, 0, 0}, 9000, 0);
    for (const float rate : {.5f, 1.f, 1.5f, 2.f}) {
        SimulationWorld world(flat.assets, flat.level);
        world.control({WorldControlKind::speed_bonus, rate - 1.f});
        for (int tick = 0; tick < 12; ++tick) world.tick();
        const auto& actor = controlled(world);
        CHECK(actor.playback.move == "RunForward");
        CHECK(actor.playback.animation_frame == static_cast<unsigned>(4 * rate));
        const auto x = center(flat, world).x;
        for (int tick = 0; tick < 6; ++tick) world.tick();
        CHECK(std::abs(center(flat, world).x - x - 60.f * rate) < .01f);
        CHECK(actor.playback.animation_frame == static_cast<unsigned>(6 * rate));
        world.tick();
        if (rate == .5f || rate == 1.5f) CHECK(actor.playback.sample_fraction == .5f);
        SimulationWorld restored(flat.assets, flat.level);
        restored.restore(read_world_checkpoint(save_world_checkpoint(world.state())));
        for (int tick = 0; tick < 30; ++tick) {
            world.tick();
            restored.tick();
            CHECK(world.state() == restored.state());
        }
    }
}

void slope_slowdown_ends_in_air_and_never_applies_to_flat_ground() {
    auto flat = hit_fixture("RunForward", {0, 0, 0});
    add_surface(flat, {-1000, 0, 0}, 9000, 0);
    SimulationWorld ground(flat.assets, flat.level);
    for (unsigned tick = 0; tick < 12; ++tick) ground.tick();
    CHECK(controlled(ground).horizontal.platform);
    ground.control({WorldControlKind::hit});
    CHECK(controlled(ground).playback.move == "FlyObjectCollision" && controlled(ground).slope_slowdown == 0);

    auto ledge = hit_fixture("SlopeRun", {0, 0, 0});
    add_surface(ledge, {-1000, 500, 0}, 1300, 650);
    Reaction jump; jump.move = "Fly"; jump.first_frame = 1;
    ledge.assets.rules.reactions.push_back(jump);
    MovementInterval leave; leave.last = 100;
    MovementEventRule rule; rule.event = MovementEvent::horizontal_detector; rule.detector_event = 2;
    rule.reactions = {static_cast<ReactionId>(ledge.assets.rules.reactions.size() - 1)};
    leave.events.push_back(rule);
    ledge.assets.rules.moves.at("SlopeRun").intervals.push_back(leave);
    SimulationWorld edge(ledge.assets, ledge.level);
    for (unsigned tick = 0; tick < 12; ++tick) edge.tick();
    edge.control({WorldControlKind::hit});
    CHECK(controlled(edge).slope_slowdown == slope_slowdown_ticks);
    unsigned ticks{};
    while (controlled(edge).playback.move != "Fly" && ticks < slope_slowdown_ticks) { edge.tick(); ++ticks; }
    CHECK(controlled(edge).playback.move == "Fly" && ticks < slope_slowdown_ticks);
    edge.tick();
    CHECK(controlled(edge).slope_slowdown == 0 && !controlled(edge).dead);
}

HitFixture slope_exit_fixture(std::optional<Vector3> wall) {
    auto fixture = hit_fixture("SlopeRun", {0, 0, 0});
    add_surface(fixture, {-1000, 500, 0}, 1300, 650);
    auto definition = fixture.assets.moves.at("SlopeRun");
    definition.name = "Jump"; definition.velocity = {8, -4, 0};
    fixture.assets.moves.emplace("Jump", definition);
    auto& rules = fixture.assets.rules;
    auto jump = rules.moves.at("SlopeRun"); jump.intervals.clear();
    MovementInterval guarded; guarded.last = 100; guarded.safe_horizontal = guarded.safe_vertical = true;
    jump.intervals.push_back(guarded);
    rules.moves.emplace("Jump", jump);
    Reaction reaction; reaction.move = "Jump"; reaction.first_frame = 1;
    rules.reactions.push_back(reaction);
    const auto next = static_cast<ReactionId>(rules.reactions.size() - 1);
    MovementInterval leave; leave.last = 100; leave.safe_vertical = true;
    MovementEventRule rule; rule.event = MovementEvent::horizontal_detector; rule.detector_event = 2; rule.reactions = {next};
    leave.events.push_back(rule);
    rules.moves.at("SlopeRun").intervals.push_back(leave);
    MovementInterval repeat; repeat.last = 15;
    MovementEventRule end; end.event = MovementEvent::end; end.reactions = {next};
    repeat.events.push_back(end);
    rules.moves.at("Jump").intervals.push_back(repeat);
    if (wall) {
        add_surface(fixture, *wall, 4000, 0);
        fixture.level.runners.back().authored.attributes["Height"] = "8000";
    }
    return fixture;
}

void slope_slowdown_needs_floor_or_wall_support_in_every_move_type() {
    for (const auto wall : {false, true}) {
        const auto fixture = slope_exit_fixture(wall ? std::optional(Vector3{330, -4000, 0}) : std::nullopt);
        SimulationWorld world(fixture.assets, fixture.level), restored(fixture.assets, fixture.level);
        for (unsigned tick = 0; tick < 12; ++tick) world.tick();
        world.control({WorldControlKind::hit});
        CHECK(controlled(world).slope_slowdown == slope_slowdown_ticks);
        unsigned airborne{}, contact{};
        for (unsigned tick = 0; tick < 100 && !controlled(world).dead; ++tick) {
            restored.restore(read_world_checkpoint(save_world_checkpoint(world.state())));
            world.tick(); restored.tick();
            CHECK(restored.state() == world.state());
            const auto& actor = controlled(world);
            CHECK(fixture.assets.moves.at(actor.playback.move).type == 1);
            if (actor.horizontal.platform) CHECK(actor.slope_slowdown == slope_slowdown_ticks - tick - 1);
            else if (actor.vertical.platform) { ++contact; CHECK(actor.playback.move == "Jump" && actor.slope_slowdown == slope_slowdown_ticks - tick - 1); }
            else { ++airborne; CHECK(actor.playback.move == "Jump" && (airborne == 1 || actor.slope_slowdown == 0)); }
        }
        CHECK(wall ? contact > 0 : airborne > 20 && contact == 0);
    }

    auto flat = hit_fixture("RunForward", {0, 0, 0});
    add_surface(flat, {-1000, 0, 0}, 9000, 0);
    SimulationWorld ground(flat.assets, flat.level);
    for (unsigned tick = 0; tick < 12; ++tick) ground.tick();
    auto carried = ground.state();
    carried.actors[0].movement.slope_slowdown = slope_slowdown_ticks;
    ground.restore(carried);
    for (unsigned tick = 0; tick < slope_slowdown_ticks; ++tick) {
        ground.tick();
        CHECK(controlled(ground).horizontal.platform && controlled(ground).slope_slowdown == slope_slowdown_ticks - tick - 1);
    }
}

void scripts_that_replace_or_kill_the_runner_end_the_slope_slowdown() {
    for (const auto& action : {authored("ForceAnimation", {{"Name", "SlopeRun"}, {"Model", "Player"}, {"Frame", "1"}}),
             authored("Spawn", {{"Model", "Player"}, {"Spawn", "DefaultSpawn"}}), authored("Kill", {{"Model", "Player"}}),
             authored("Control", {{"Model", "Player"}, {"Switch", "Off"}})}) {
        auto fixture = hit_fixture("SlopeRun", {0, 0, 0});
        add_surface(fixture, {-10000, 5000, 0}, 20000, 10000);
        LevelRunnerDefinition trigger; trigger.id = static_cast<EntityId>(fixture.level.runners.size());
        trigger.kind = RunnerKind::trigger; trigger.position = {20000, 20000, 0};
        trigger.trigger_program = authored("TriggerProgram", {}, {
            authored("Loop", {}, {authored("Events", {}, {authored("OnStartGame")}), authored("Actions", {}, {authored("SetTimer", {{"Frames", "30"}})})}),
            authored("Loop", {}, {authored("Events", {}, {authored("Timeout")}), authored("Actions", {}, {action})})});
        fixture.level.runners.push_back(trigger);
        SimulationWorld world(fixture.assets, fixture.level);
        for (unsigned tick = 0; tick < 12; ++tick) world.tick();
        world.control({WorldControlKind::hit});
        for (unsigned tick = 0; tick < 10; ++tick) world.tick();
        CHECK(controlled(world).slope_slowdown == slope_slowdown_ticks - 10);
        for (unsigned tick = 0; tick < 10; ++tick) world.tick();
        CHECK(controlled(world).slope_slowdown == (action.tag == "Control" ? slope_slowdown_ticks - 20 : 0));
    }
}

void airborne_hits_recover_on_slopes_but_not_through_walls() {
    for (const auto reverse : {false, true}) for (const auto uphill : {true, false}) {
        auto fixture = hit_fixture("Fly", {0, -40, 0}, reverse);
        const auto rise = (uphill ? 1.f : -1.f) * (reverse ? -1.f : 1.f) * 10000;
        add_surface(fixture, {-10000, rise / 2, 0}, 20000, rise);
        SimulationWorld world(fixture.assets, fixture.level);
        world.tick();
        world.control({WorldControlKind::hit});
        bool recovered{};
        for (unsigned tick = 0; tick < 400; ++tick) {
            world.tick();
            recovered |= controlled(world).playback.move == (uphill ? "SlopeLandingLow" : "SlopeSlideLanding") && controlled(world).slope_slowdown > 0;
            CHECK(!controlled(world).dead);
        }
        CHECK(recovered && controlled(world).slope_slowdown == 0);
        CHECK(controlled(world).playback.move == (uphill ? "SlopeRun" : "SlopeSlide"));
    }
    for (const auto rise : {0.f, 100.f}) {
        auto wall = hit_fixture("Fly", {0, 0, 0});
        add_surface(wall, {200, -800, 0}, 400, rise);
        wall.level.runners.back().authored.attributes["Height"] = "1600";
        wall.level.runners.back().authored.attributes["Height1"] = std::to_string(1600 + static_cast<int>(rise));
        auto& collision = wall.assets.rules.moves.at("FlyObjectCollision").intervals;
        std::erase_if(collision, [](const auto& interval) { return interval.events.front().event == MovementEvent::horizontal_detector; });
        set_struck_toe(wall, {60, -60, 0});
        SimulationWorld world(wall.assets, wall.level);
        world.control({WorldControlKind::hit});
        for (unsigned tick = 0; tick < 60 && !controlled(world).dead; ++tick) world.tick();
        CHECK(controlled(world).dead && controlled(world).slope_slowdown == 0);
    }
}

}

int main() {
    return run_tests({native_runner_order_requires_a_complete_permutation, animation_format_and_invalid_data, quadratic_pose_sampling_and_direction,
        contact_classification_preserves_sweeps_and_boundaries,
        contact_protection_prioritizes_reaction_then_windows_then_sensor,
        bound_reversal_preserves_world_velocity_and_consumed_samples,
        inertia_and_bound_trajectory, node_physics_and_constraint_order,
        rejected_transition_preserves_actor, translated_checkpoint_continuation,
        cloth_frame_width_and_mirrored_limbs, macro_nodes_and_platform_translation,
        swept_detectors_and_sloping_platforms, buffered_input_and_reaction_conditions,
        world_owned_random_reaction_selection, script_numeric_expressions_and_model_values,
        script_integers_follow_the_original_leading_number_rule, slide_keeps_its_actor_filter_when_follow_ai_is_empty,
        a_missing_local_spawn_withdraws_the_model_and_continues_the_script,
        world_timers_delayed_actions_and_restoration, coin_spawns_respect_authored_budget_groups_and_server_chance,
        trick_contact_keeps_the_authored_position_and_activation_window, primitive_model_offsets_do_not_change_the_generic_runner_basis,
        world_transformations_move_nested_objects_and_restore,
        authoritative_directives_replay_with_inputs_and_checkpoint_repair,
        crouch_uses_the_run_group_at_the_end_of_another_move,
        crouch_is_predicted_timed_cancelled_and_restored,
        scripted_presentation_is_checkpointed_ordered_and_uses_gameplay_time,
        npc_charge_notices_are_not_level_runner_executions,
        struck_fall_continues_until_a_real_surface, falls_without_an_authored_continuation_keep_falling,
        hits_during_unbound_landings_keep_server_and_prediction_running, slope_hits_slow_the_runner_and_restore_the_original_pace,
        infection_changes_sprint_entry_but_preserves_full_sprint, fractional_running_keeps_travel_across_clip_boundaries,
        running_animation_and_travel_use_the_same_rate, repeated_slope_hits_refresh_and_pause_holds_the_slowdown, slope_slowdown_ends_in_air_and_never_applies_to_flat_ground,
        slope_slowdown_needs_floor_or_wall_support_in_every_move_type, scripts_that_replace_or_kill_the_runner_end_the_slope_slowdown,
        airborne_hits_recover_on_slopes_but_not_through_walls,
        cosmetic_constraints_preserve_the_predicted_body_and_derive_skin_nodes});
}