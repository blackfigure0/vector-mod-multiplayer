#include "gameplay/client_crouch.hpp"
#include "presentation/motion.hpp"
#include "network/resource_hash.hpp"
#include "replication/runner_crouch.hpp"
#include "../round_snapshot_fixture.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>

using namespace multiplayer;

namespace {

struct CrouchHost {
    CrouchHost() {
        api.abi_version = VMOD_ABI_VERSION;
        api.size = sizeof(api);
        api.context = this;
        api.capabilities = VMOD_CAP_LOCAL_POSE | VMOD_CAP_INPUT;
        api.sample_input = [](void* context, const vmod_input_request* request, vmod_input_sample* sample) -> vmod_status {
            const auto& host = *static_cast<CrouchHost*>(context);
            if (host.fail_sample) return VMOD_NOT_FOUND;
            *sample = host.input;
            for (size_t index = 0; index < std::size(sample->keyboard); ++index)
                sample->keyboard[index] &= request->keyboard[index];
            return VMOD_OK;
        };
        api.routed_input = [](void* context, uint32_t* mode, uint32_t* actions) -> vmod_status {
            const auto& host = *static_cast<CrouchHost*>(context);
            if (host.fail_routing) return VMOD_NOT_FOUND;
            *mode = host.routing;
            *actions = host.routing < VMOD_INPUT_CUSTOM ? 0u : host.actions | (host.pressed ? VMOD_INPUT_CROUCH : 0u);
            return VMOD_OK;
        };
        api.set_local_pose = [](void* context, const vmod_local_pose* pose) -> vmod_status {
            auto& host = *static_cast<CrouchHost*>(context);
            if (pose && host.fail_pose) return VMOD_NOT_SUPPORTED;
            host.pose.clear();
            if (pose) {
                for (uint32_t index = 0; index < pose->point_count; ++index) {
                    const auto* point = pose->points[index];
                    host.pose.push_back({point[0], point[1], point[2]});
                }
            }
            return VMOD_OK;
        };
    }

    vmod_api api{};
    vmod_input_sample input{.focused = 1};
    uint32_t routing{VMOD_INPUT_CUSTOM};
    bool fail_sample{};
    bool fail_routing{};
    bool fail_pose{};
    bool pressed{};
    uint32_t actions{VMOD_INPUT_RIGHT};
    std::vector<std::array<float, 3>> pose;
};

void physical_crouch_and_native_movement_share_the_alias_path(MotionCatalog& catalog) {
    const Json mesh{{"node_names", Json::array({"NHead", "NToe_1", "NPivot"})}};
    const auto mode = round_fixture({{"mode", "hunter"}, {"phase", "running"}, {"hunter", "2"}, {"round", 1},
        {"runner_crouch", true}, {"runner_crouch_grounded", true}, {"runner_crouch_full", true}});
    vmod_scene_frame frame{};
    frame.state = VMOD_SCENE_PLAYING;
    frame.generation = frame.sequence = frame.mesh_revision = 1;
    frame.point_count = 3;
    frame.points[0][1] = -70;
    frame.points[1][1] = 70;
    std::ranges::copy(std::string_view("RunForward"), frame.animation);
    vmod_scene_actor actor{};
    actor.flags = VMOD_CONTACT_ACTIVE;
    actor.run_window = actor.direction = 1;
    CrouchHost host;
    host.routing = VMOD_INPUT_ALIASES;
    host.input.focus_generation = 3;
    ClientCrouch crouch(host.api);
    const auto key = [&](unsigned code, bool down) {
        const auto mask = uint32_t{1} << (code % 32);
        if (down) host.input.keyboard[code / 32] |= mask;
        else host.input.keyboard[code / 32] &= ~mask;
    };
    const bool tracing = GetEnvironmentVariableW(L"VECTOR_DEBUG_SESSION", nullptr, 0) != 0;
    const auto update = [&](double now) {
        if (tracing) std::this_thread::sleep_for(std::chrono::milliseconds(60));
        crouch.update(frame, actor, mesh, catalog, mode, 1, true, now);
    };
    update(10.);
    key('E', true);
    update(10.01);
    CHECK(crouch.visible());
    update(10.25);
    CHECK(crouch.low_pose() && host.pose[0][1] > frame.points[0][1]);
    key(0x28, true);
    update(10.26);
    CHECK(!crouch.visible() && host.pose.empty());
    key(0x28, false);
    update(13.);
    CHECK(!crouch.visible());
    key('E', false);
    update(13.01);
    key('E', true);
    update(13.02);
    CHECK(crouch.visible());
    host.input.focused = 0;
    ++host.input.focus_generation;
    update(13.03);
    CHECK(!crouch.visible() && host.pose.empty());
    host.input.focused = 1;
    ++host.input.focus_generation;
    update(16.);
    update(16.01);
    CHECK(!crouch.visible());
    key('E', false);
    update(16.02);
    key('E', true);
    update(16.03);
    CHECK(crouch.visible());
    host.fail_sample = true;
    update(16.04);
    CHECK(!crouch.visible());
    host.fail_sample = false;
    update(19.);
    CHECK(!crouch.visible());
    key('E', false);
    update(19.01);
    key('E', true);
    update(19.02);
    CHECK(crouch.visible());
    host.fail_routing = true;
    update(19.03);
    CHECK(!crouch.visible());
    host.fail_routing = false;
    update(22.);
    CHECK(!crouch.visible());
    key('E', false);
    update(22.01);
    key('E', true);
    update(22.02);
    CHECK(crouch.visible());
    auto hunter = mode;
    hunter.hunter->hunter = 1;
    crouch.update(frame, actor, mesh, catalog, hunter, 1, true, 22.03);
    CHECK(!crouch.visible() && host.pose.empty());
    update(25.);
    update(25.01);
    CHECK(!crouch.visible());
    key('E', false);
    update(25.02);
    key('E', true);
    host.fail_pose = true;
    update(25.03);
    CHECK(!crouch.visible() && !crouch.protected_pose());
    host.fail_pose = false;
    update(28.);
    CHECK(!crouch.visible());
    key('E', false);
    update(28.01);
    key('E', true);
    update(28.02);
    CHECK(crouch.visible());
    frame.state = VMOD_SCENE_PAUSED;
    update(28.03);
    CHECK(!crouch.visible());
    frame.state = VMOD_SCENE_PLAYING;
    update(31.);
    CHECK(!crouch.visible());

    crouch.reset();
    host.routing = VMOD_INPUT_CUSTOM_BACKGROUND;
    host.input.focused = 0;
    host.actions = 0;
    host.pressed = false;
    update(32.);
    host.pressed = true;
    update(32.01);
    CHECK(crouch.visible());
    host.input.focused = 1;
    ++host.input.focus_generation;
    host.routing = VMOD_INPUT_ALIASES;
    update(32.02);
    CHECK(!crouch.visible() && host.pose.empty());
    update(35.);
    CHECK(!crouch.visible());
    key('E', false);
    update(35.01);
    key('E', true);
    update(35.02);
    CHECK(crouch.visible());

    crouch.reset();
    host.routing = VMOD_INPUT_CUSTOM;
    host.pressed = false;
    update(36.);
    CHECK(!crouch.visible());
    host.pressed = true;
    update(36.01);
    CHECK(crouch.visible());
    host.actions = VMOD_INPUT_DOWN;
    update(36.02);
    CHECK(!crouch.visible());
}

void crouch_replaces_all_body_joints_with_the_authored_animation(MotionCatalog& catalog) {
    enum Joint { front_hip, back_hip, neck, head, shoulder, wrist, knee, ankle, toe, heel, pivot, count };
    const Json mesh{{"node_names", Json::array({"NHip_1", "NHip_2", "NNeck", "NHead", "NShoulder_1",
                                                "NWrist_1", "NKnee_1", "NAnkle_1", "NToe_1", "NHeel_1", "NPivot"})}};
    const Json mode{{"mode", "hunter"}, {"phase", "running"}, {"hunter", "2"}, {"round", 1},
                    {"runner_crouch", true}, {"runner_crouch_grounded", true}, {"runner_crouch_full", true}};
    vmod_scene_frame frame{};
    frame.state = VMOD_SCENE_PLAYING;
    frame.generation = 1;
    frame.mesh_revision = 1;
    frame.point_count = count;
    frame.anchor[0] = 120.f;
    std::ranges::copy(std::string_view("RunForward"), frame.animation);
    const float native[count][3]{{0, 0, 5}, {0, 0, -5}, {24, -37, 0}, {35, -55, 0}, {20, -30, 7},
                                {52, -21, 8}, {-14, 34, 5}, {-26, 66, 5}, {-14, 78, 5}, {-31, 75, 5}, {0, 0, 4}};
    for (unsigned index = 0; index < count; ++index) {
        std::ranges::copy(native[index], frame.points[index]);
        frame.points[index][0] += frame.anchor[0];
    }
    vmod_scene_actor actor{};
    actor.flags = VMOD_CONTACT_ACTIVE;
    actor.run_window = 1;
    actor.direction = 1;

    CrouchHost host;
    ClientCrouch crouch(host.api);
    crouch.update(frame, actor, mesh, catalog, round_fixture(mode), 1, true, 10.);
    host.pressed = true;
    crouch.update(frame, actor, mesh, catalog, round_fixture(mode), 1, true, 10.05);
    CHECK(crouch.protected_pose() && !crouch.low_pose());
    host.pressed = false;
    std::array<float, 3> previous_wrist{};
    for (const auto time : {10.28, 10.40}) {
        crouch.update(frame, actor, mesh, catalog, round_fixture(mode), 1, true, time);
        CHECK(crouch.protected_pose());
        CHECK(host.pose.size() == count);
        const auto authored = catalog.crouch(mesh.at("node_names"), time - 10.05 - .08, actor.direction);
        CHECK(authored && authored->unmapped.empty());
        const std::array origin{120., 78. - authored->support_height, 4.};
        for (unsigned joint = 0; joint < count; ++joint) {
            for (size_t axis = 0; axis < 3; ++axis) {
                CHECK(std::abs(host.pose[joint][axis] - (origin[axis] + authored->points[joint][axis])) < .001);
            }
        }
        CHECK(!std::ranges::equal(host.pose[pivot], frame.points[pivot]));
        CHECK(frame.points[pivot][1] == native[pivot][1]);
        if (time == 10.40) CHECK(host.pose[wrist] != previous_wrist);
        previous_wrist = host.pose[wrist];
        frame.points[wrist][0] -= 60.f;
    }
    CHECK(std::string_view(frame.animation) == "RunForward");
    frame.points[front_hip][1] = frame.points[back_hip][1] = 18.f;
    crouch.update(frame, actor, mesh, catalog, round_fixture(mode), 1, true, 10.45);
    CHECK(std::abs((host.pose[front_hip][1] + host.pose[back_hip][1]) / 2. - 18.) < .001);
    frame.points[front_hip][1] = frame.points[back_hip][1] = 0.f;
    crouch.update(frame, actor, mesh, catalog, round_fixture(mode), 1, true, 10.775);
    CHECK(crouch.rising() && crouch.protected_pose());
    const auto low = catalog.crouch(mesh.at("node_names"), .725 - .08, actor.direction);
    CHECK(low);
    const auto low_wrist = 78. - low->support_height + low->points[wrist][1];
    CHECK(std::abs(host.pose[wrist][1] - std::lerp(static_cast<double>(native[wrist][1]), low_wrist, .5)) < .001);
    std::ranges::copy(std::string_view("WallCollisionFromRun"), frame.animation);
    crouch.update(frame, actor, mesh, catalog, round_fixture(mode), 1, true, 10.86);
    CHECK(host.pose.empty() && !crouch.protected_pose());
    for (const auto action : {VMOD_INPUT_UP, VMOD_INPUT_DOWN, VMOD_INPUT_LEFT, VMOD_INPUT_RIGHT, VMOD_INPUT_SHOOT}) {
        std::fill(std::begin(frame.animation), std::end(frame.animation), '\0');
        std::ranges::copy(std::string_view("RunForward"), frame.animation);
        crouch.reset();
        host.actions = 0;
        host.pressed = false;
        crouch.update(frame, actor, mesh, catalog, round_fixture(mode), 1, true, 20.);
        host.pressed = true;
        crouch.update(frame, actor, mesh, catalog, round_fixture(mode), 1, true, 20.01);
        CHECK(crouch.protected_pose());
        host.actions = action;
        crouch.update(frame, actor, mesh, catalog, round_fixture(mode), 1, true, 20.02);
        CHECK(host.pose.empty() && !crouch.protected_pose());
        host.actions = 0;
        crouch.update(frame, actor, mesh, catalog, round_fixture(mode), 1, true, 23.);
        CHECK(!crouch.visible());
    }
    crouch.reset();
    host.actions = 0;
    host.pressed = false;
    crouch.update(frame, actor, mesh, catalog, round_fixture(mode), 1, true, 25.);
    host.actions = VMOD_INPUT_SPRINT;
    host.pressed = true;
    crouch.update(frame, actor, mesh, catalog, round_fixture(mode), 1, true, 25.01);
    CHECK(crouch.visible() && crouch.protected_pose());
    host.pressed = false;
    crouch.update(frame, actor, mesh, catalog, round_fixture(mode), 1, true, 25.25);
    CHECK(crouch.low_pose() && crouch.protected_pose());
    host.actions = 0;
    for (const auto blocked_mode : {"free_roam", "one_life", "team", "hunter"}) {
        auto restricted = mode;
        restricted["mode"] = blocked_mode;
        if (std::string_view(blocked_mode) == "free_roam") restricted["phase"] = "idle";
        if (std::string_view(blocked_mode) == "hunter") restricted["hunter"] = "1";
        crouch.reset();
        host.pressed = false;
        crouch.update(frame, actor, mesh, catalog, round_fixture(restricted), 1, true, 30.);
        host.pressed = true;
        crouch.update(frame, actor, mesh, catalog, round_fixture(restricted), 1, true, 30.01);
        CHECK(!crouch.visible() && !crouch.protected_pose() && host.pose.empty());
    }
}

void grounded_run_has_authored_foot_support(MotionCatalog& catalog) {
    const auto support = catalog.support_height("RunForward", 6, 1, 3);
    CHECK(support && *support > 65. && *support < 100.);
    CHECK(!catalog.support_height("RunForward", 0, 1, 3));
    const auto feet = Json::array({"NAnkle_1", "NAnkle_2", "NPivot", "NHip_1", "NHip_2"});
    const auto end = catalog.match_run_stride({Point{-51.388, 63.321}, Point{-8.224, 28.209}});
    const auto first = catalog.match_run_stride({Point{-64.256, 59.843}, Point{-.395, 30.551}});
    CHECK(end && first && !catalog.match_run_stride({Point{}, Point{}}));
    CHECK(std::abs(184.431 + end->support_height - 265.1) < .3);
    CHECK(std::abs(183.383 + first->support_height - 265.1) < .3);
    const auto last_pose = catalog.crouch(feet, end->crawl_time, 1);
    const auto first_pose = catalog.crouch(feet, first->crawl_time, 1);
    CHECK(last_pose && first_pose && last_pose->points != first_pose->points);
    for (size_t joint = 0; joint < feet.size(); ++joint) {
        for (size_t axis = 0; axis < 3; ++axis) {
            CHECK(std::abs(last_pose->points[joint][axis] - first_pose->points[joint][axis]) < 20.);
        }
    }
    CHECK(catalog.support_height("RunForward", 16, 3, 3));
}

void phase_selection_preserves_direction_and_cycle_keys(MotionCatalog& catalog) {
    const auto ankles = Json::array({"NAnkle_1", "NAnkle_2"});
    for (const auto direction : {-1, 0, 1}) {
        for (unsigned key = 0; key < 15; ++key) {
            const auto time = key / 24.;
            const auto pose = catalog.crouch(ankles, time, direction);
            CHECK(pose && pose->unmapped.empty());
            const auto& a = pose->points[0];
            const auto& b = pose->points[1];
            CHECK(catalog.crouch_start_time({a[0] - b[0], a[1] - b[1]}, direction) == time);
        }
    }
}

void sampling_preserves_node_order_macros_and_missing_nodes(MotionCatalog& catalog) {
    const auto names = Json::array({"NHead", "NPivot", "NHead", "Cap-MacroNode201", "UnknownClothingPoint"});
    const auto pose = catalog.crouch(names, .317, -1);
    CHECK(pose && pose->unmapped == std::vector<size_t>{4});
    CHECK(pose->points[0] == pose->points[2]);
    CHECK(pose->points[1] == (MotionCatalog::Position{0., 0., 0.}));
    const auto macro = catalog.crouch(Json::array({"Cap-MacroNode201"}), .317, -1);
    CHECK(macro && macro->points[0] == pose->points[3]);
    CHECK(macro->support_height == pose->support_height);
    CHECK(!catalog.crouch(Json::array({"NHead", 4}), .317, -1));
    const auto valid = catalog.crouch(Json::array({"NHead"}), .317, -1);
    CHECK(valid && valid->points[0] == pose->points[0]);
}

void loader_failures(const std::filesystem::path& root, const PlayerState& state, const Motion& motion) {
    using Stage = MotionCatalog::LoadStage;
    const MotionCatalog::LoadObserver failures[]{
        [](Stage stage) { if (stage == Stage::decode) throw std::bad_alloc(); },
        [](Stage stage) { if (stage == Stage::cache) throw std::bad_alloc(); },
        [](Stage) { throw std::runtime_error(std::string(512, 'x')); }
    };
    for (const auto fail : failures) {
        MotionCatalog catalog(root / "catalog.json", root / "clips.bin", MotionCatalog::Loading::background, fail);
        CHECK(!catalog.expand(motion, state));
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        std::string error;
        while (error.empty() && std::chrono::steady_clock::now() < until) {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            error = catalog.take_load_error();
        }
        CHECK(error == (fail == failures[2] ? std::string(255, 'x') : "Could not allocate animation clip"));
        CHECK(!catalog.expand(motion, state) && catalog.take_load_error().empty());
        CHECK(catalog.crouch(Json::array({"NHead"}), .25, 1));
    }
}

void background_clip_load_preserves_the_verified_pose(const std::filesystem::path& root, const PlayerState& state,
                                                     const Motion& motion, const Pose& expected) {
    MotionCatalog catalog(root / "catalog.json", root / "clips.bin", MotionCatalog::Loading::background);
    CHECK(!catalog.expand(motion, state));
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    std::optional<Pose> loaded;
    while (!loaded && std::chrono::steady_clock::now() < deadline) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
        loaded = catalog.expand(motion, state);
    }
    CHECK(loaded && loaded->vertices == expected.vertices && loaded->depths == expected.depths);
    CHECK(catalog.take_load_error().empty());
    CHECK(catalog.crouch(Json::array({"NHead"}), .25, 1));
}

}

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    try {
        CHECK(resource_sha256(std::string_view("abc")) == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
        const std::filesystem::path root = argv[1];
        MotionCatalog catalog(root / "catalog.json", root / "clips.bin");
        const auto state = read_state(Json::parse(
            R"({"epoch":1,"level":"test","mesh":{"count":3,"triangles":[[0,1,2]],"capsules":[],"node_names":["NPivot","NChest","NHip_1"]}})"));
        CHECK(state);
        Motion motion{};
        motion.player = 2;
        motion.epoch = 1;
        motion.sequence = 1;
        motion.stamp = 1;
        motion.frame = 8;
        motion.step = 2;
        motion.divisions = 4;
        motion.direction = 1;
        motion.root = {12., -2., 4.};
        const auto pose = catalog.expand(motion, *state);
        CHECK(pose && pose->vertices[0] == Point{12., -2.});
        CHECK(std::abs(pose->vertices[1][0] - 21.220237731933594) < 1e-6);
        CHECK(std::abs(pose->vertices[1][1] + 33.917831420898438) < 1e-6);
        CHECK(std::abs(pose->depths[1] - 9.412621710449457) < 1e-6);
        loader_failures(root, *state, motion);
        background_clip_load_preserves_the_verified_pose(root, *state, motion, *pose);
        auto shifted = *pose;
        shifted.vertices[2][0] += 1;
        const auto encoded = catalog.compress(shifted, *state->mesh, "AboveCarStart", 8, 2, 4, 1);
        CHECK(encoded && encoded->size() < 64);
        const auto packet = decode_motion(*encoded);
        CHECK(packet && packet->corrections.size() == 1 && packet->corrections[0].first == 2);
        const auto result = catalog.expand(*packet, *state);
        CHECK(result && std::abs(result->vertices[2][0] - shifted.vertices[2][0]) < 1e-6);
        const auto packed = catalog.compress(shifted, *state->mesh, "AboveCarStart", 8, 2, 4, 1, true);
        CHECK(packed && packed->size() <= encoded->size());
        const auto compact = decode_motion(*packed);
        CHECK(compact && compact->corrections == packet->corrections);
        const auto expanded = catalog.expand(*compact, *state);
        CHECK(expanded && expanded->vertices == result->vertices && expanded->depths == result->depths);
        const auto crouch = catalog.crouch(Json::array({"NPivot", "NHead", "CustomClothingPoint"}), .25, 1);
        CHECK(crouch && crouch->points.size() == 3 && crouch->unmapped == std::vector<size_t>{2});
        CHECK(crouch->points[0] == (MotionCatalog::Position{0., 0., 0.}));
        CHECK(crouch->points[1] != crouch->points[0]);
        const auto before = catalog.crouch(Json::array({"NHead"}), .24999, 1);
        const auto after = catalog.crouch(Json::array({"NHead"}), .25001, 1);
        CHECK(before && after && before->points[0] != after->points[0]);
        for (size_t axis = 0; axis < 3; ++axis) {
            CHECK(std::abs(before->points[0][axis] - after->points[0][axis]) < .02);
        }
        const auto end = catalog.crouch(Json::array({"NHead"}), .70, 1);
        const auto rising = catalog.crouch(Json::array({"NHead"}), .73, 1);
        CHECK(end && rising && end->points != rising->points);
        const auto ankles = Json::array({"NAnkle_1", "NAnkle_2"});
        for (const auto direction : {-1, 1}) {
            const auto phase = catalog.crouch(ankles, .25, direction);
            CHECK(phase);
            const auto& a = phase->points[0];
            const auto& b = phase->points[1];
            CHECK(catalog.crouch_start_time({a[0] - b[0], a[1] - b[1]}, direction) == .25);
            const auto left = catalog.crouch(ankles, .625 - .000001, direction);
            const auto right = catalog.crouch(ankles, .625 + .000001, direction);
            CHECK(left && right);
            for (size_t foot = 0; foot < 2; ++foot) {
                for (size_t axis = 0; axis < 3; ++axis) CHECK(std::abs(left->points[foot][axis] - right->points[foot][axis]) < .01);
            }
        }
        crouch_replaces_all_body_joints_with_the_authored_animation(catalog);
        physical_crouch_and_native_movement_share_the_alias_path(catalog);
        grounded_run_has_authored_foot_support(catalog);
        phase_selection_preserves_direction_and_cycle_keys(catalog);
        sampling_preserves_node_order_macros_and_missing_nodes(catalog);
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}