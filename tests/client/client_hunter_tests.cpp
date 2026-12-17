#include "gameplay/client_hunter.hpp"
#include "../round_snapshot_fixture.hpp"

#include <algorithm>

using namespace multiplayer;

namespace {

struct HunterHost {
    HunterHost() {
        api.abi_version = VMOD_ABI_VERSION;
        api.size = sizeof(api);
        api.context = this;
        api.capabilities = VMOD_CAP_LOCAL_AIM;
        api.set_local_aim = [](void* context, uint64_t, float weight) -> vmod_status {
            static_cast<HunterHost*>(context)->aim = weight;
            return VMOD_OK;
        };
        api.scene_actor_action = [](void* context, uint64_t, uint32_t action) -> vmod_status {
            static_cast<HunterHost*>(context)->actions.push_back(action);
            return VMOD_OK;
        };
        frame.generation = 1;
        std::ranges::copy(std::string_view("Jump"), frame.animation);
        actor.run_window = true;
    }

    vmod_api api{};
    vmod_scene_frame frame{};
    vmod_scene_actor actor{};
    float aim{};
    vmod_input_sample input{};
    std::vector<uint32_t> actions;
};

Json shooting() {
    return {{"mode", "hunter"}, {"phase", "running"}, {"round", 1}, {"hunter", "2"},
        {"abilities", {{"serial", 1}, {"kind", "shoot"}, {"fired", false}, {"hits", Json::object()}}}};
}

void fallback_bindings_respect_hunter_role_and_custom_routing() {
    HunterHost host;
    host.api.capabilities |= VMOD_CAP_INPUT;
    host.input.focused = 1;
    host.api.sample_input = [](void* context, const vmod_input_request* request, vmod_input_sample* output) -> vmod_status {
        CHECK(!(request->keyboard['E' / 32] & (1u << ('E' % 32))));
        CHECK(request->keyboard['Q' / 32] & (1u << ('Q' % 32)));
        CHECK(!(request->keyboard[0xa0 / 32] & (1u << (0xa0 % 32))));
        *output = static_cast<HunterHost*>(context)->input;
        for (size_t index = 0; index < std::size(output->keyboard); ++index)
            output->keyboard[index] &= request->keyboard[index];
        return VMOD_OK;
    };
    host.api.routed_input = [](void*, uint32_t* mode, uint32_t* actions) -> vmod_status {
        *mode = VMOD_INPUT_ALIASES;
        *actions = 0;
        return VMOD_OK;
    };
    ClientHunter hunter(host.api);
    auto state = shooting();
    state["abilities"]["kind"] = "";
    host.input.keyboard['E' / 32] = 1u << ('E' % 32);
    CHECK(hunter.actions(host.frame, host.actor, round_fixture(state), 3, true, 10., 10.).empty());
    const auto sprint = hunter.actions(host.frame, host.actor, round_fixture(state), 2, true, 10.1, 10.1);
    CHECK(sprint.empty());
    host.input.keyboard['E' / 32] = 0;
    host.input.keyboard[0xa0 / 32] = 1u << (0xa0 % 32);
    CHECK(hunter.actions(host.frame, host.actor, round_fixture(state), 2, true, 10.2, 10.2).empty());
    host.input.keyboard['Q' / 32] = 1u << ('Q' % 32);
    const auto shot = hunter.actions(host.frame, host.actor, round_fixture(state), 2, true, 10.3, 10.3);
    CHECK(shot.size() == 1 && shot[0]["kind"] == "shoot");
    host.api.routed_input = [](void*, uint32_t* mode, uint32_t* actions) -> vmod_status {
        *mode = VMOD_INPUT_CUSTOM;
        *actions = VMOD_INPUT_SPRINT;
        return VMOD_OK;
    };
    host.input.keyboard['E' / 32] = 1u << ('E' % 32);
    CHECK(hunter.actions(host.frame, host.actor, round_fixture(state), 2, true, 10.4, 10.4).empty());
}

void legacy_sprint_grant_is_ignored() {
    HunterHost host; ClientHunter hunter(host.api);
    auto state = shooting(); state["abilities"]["kind"] = "sprint";
    auto round = round_fixture(state);
    std::ranges::fill(host.frame.animation, '\0'); std::ranges::copy(std::string_view("RunFastFromRun"), host.frame.animation);
    CHECK(hunter.actions(host.frame, host.actor, round, 2, true, 10., 10.).empty());
    CHECK(host.actions.empty() && host.aim == 0);
    std::ranges::fill(host.frame.animation, '\0'); std::ranges::copy(std::string_view("RunForward"), host.frame.animation);
    const auto done = hunter.actions(host.frame, host.actor, round, 2, true, 10.4, 10.4);
    CHECK(done.empty() && host.actions.empty());
}

void server_cancellation_releases_aim_and_allows_the_next_charge() {
    HunterHost host;
    ClientHunter hunter(host.api);
    auto state = shooting();
    CHECK(hunter.actions(host.frame, host.actor, round_fixture(state), 2, true, 10., 10.).empty());
    CHECK(hunter.actions(host.frame, host.actor, round_fixture(state), 2, true, 10.25, 10.25).empty());
    CHECK(host.aim > 0);
    state["abilities"]["kind"] = "";
    CHECK(hunter.actions(host.frame, host.actor, round_fixture(state), 2, true, 10.3, 10.3).empty());
    CHECK(host.aim == 0);
    CHECK(hunter.actions(host.frame, host.actor, round_fixture(state), 2, true, 11., 11.).empty());
    CHECK(host.aim == 0);
    state["abilities"]["serial"] = 2;
    state["abilities"]["kind"] = "shoot";
    CHECK(hunter.actions(host.frame, host.actor, round_fixture(state), 2, true, 12., 12.).empty());
    CHECK(hunter.actions(host.frame, host.actor, round_fixture(state), 2, true, 12.25, 12.25).empty());
    CHECK(host.aim > 0);
    hunter.reset();
    CHECK(host.aim == 0);
}

void confirmed_fire_keeps_the_normal_lowering_animation() {
    HunterHost host;
    ClientHunter hunter(host.api);
    auto state = shooting();
    CHECK(hunter.actions(host.frame, host.actor, round_fixture(state), 2, true, 10., 10.).empty());
    CHECK(hunter.actions(host.frame, host.actor, round_fixture(state), 2, true, 10.5, 10.5)[0]["kind"] == "shot_fire");
    state["abilities"]["fired"] = true;
    CHECK(hunter.actions(host.frame, host.actor, round_fixture(state), 2, true, 10.51, 10.51)[0]["kind"] == "ability_done");
    CHECK(host.aim == 1);
    state["abilities"]["kind"] = "";
    CHECK(hunter.actions(host.frame, host.actor, round_fixture(state), 2, true, 10.6, 10.6).empty());
    CHECK(host.aim > 0 && host.aim < 1);
    CHECK(hunter.actions(host.frame, host.actor, round_fixture(state), 2, true, 10.82, 10.82).empty());
    CHECK(host.aim == 0);
}

void crouch_edges_send_on_the_first_distinct_capture() {
    HunterHost host;
    ClientHunter hunter(host.api);
    auto state = shooting();
    state["session"] = std::string(32, 'a');
    hunter.actions(host.frame, host.actor, round_fixture(state), 3, true, 10., 10.);
    const Json mesh{{"node_names", Json::array({"NToe_1", "NHead"})}};
    host.frame.point_count = 2;
    host.frame.points[1][0] = 15.f;
    host.frame.points[1][1] = -70.f;
    const auto sample = [&](double time, bool active, bool action_pending = false) {
        ++host.frame.sequence;
        host.frame.seconds = time;
        return hunter.sample(host.frame, host.actor, mesh, round_fixture(state), 1, ServerClockOffset{0.}, time, active,
                             action_pending);
    };
    CHECK(sample(10., false));
    const auto start = sample(10.001, true);
    CHECK(start);
    const auto protected_sample = read_hunter_sample(*start);
    CHECK(protected_sample && protected_sample->combat && protected_sample->combat->crouching);
    CHECK(!sample(10.002, true));
    const auto interrupt = sample(10.003, false);
    CHECK(interrupt);
    const auto interrupted_sample = read_hunter_sample(*interrupt);
    CHECK(interrupted_sample && interrupted_sample->combat && !interrupted_sample->combat->crouching);
    CHECK(!sample(10.004, false));
    CHECK(sample(10.005, false, true));
    CHECK(!sample(10.006, false));
}

void hunter_combat_bounds_exclude_non_skeletal_model_points() {
    HunterHost host;
    ClientHunter hunter(host.api);
    auto state = shooting();
    state["session"] = std::string(32, 'a');
    const auto round = round_fixture(state);
    hunter.actions(host.frame, host.actor, round, 3, true, 10., 10.);
    const Json mesh{{"node_names", Json::array({"Node20", "NToe_1", "NHead", "NWrist_1", "NShoulder_1"})}};
    constexpr float points[][3]{{1070.1313f, 62.2602f}, {295.f, 146.6921f}, {244.2436f, 1.8835f},
        {249.8580f, 38.0832f}, {277.5547f, 33.6594f}};
    host.frame.anchor[0] = 295.f;
    host.frame.anchor[1] = 84.f;
    host.frame.point_count = std::size(points);
    for (std::size_t index = 0; index < std::size(points); ++index) {
        std::ranges::copy(points[index], host.frame.points[index]);
    }
    host.frame.sequence = 1;
    host.frame.seconds = 10.;
    host.actor.direction = -1;
    host.actor.contact_count = 1;
    host.actor.contacts[0] = {10., 295., 84., 7, VMOD_CONTACT_ACTIVE};

    const auto encoded = hunter.sample(host.frame, host.actor, mesh, round, 4, ServerClockOffset{0.}, 10., false);
    CHECK(encoded);
    const auto sample = read_hunter_sample(*encoded);
    CHECK(sample && sample->combat && sample->contacts.size() == 1);
    const std::array<double, 4> body_bounds{points[2][0], points[2][1], points[1][0], points[1][1]};
    CHECK(sample->combat->bounds == body_bounds);
    CHECK(sample->combat->direction == -1 && sample->combat->aim_origin);
    CHECK(sample->contacts[0].tick == 7);

    auto malformed = *sample;
    malformed.combat->bounds[2] = malformed.combat->bounds[0] + 400.;
    const auto malformed_packet = encode_hunter_sample(malformed);
    CHECK(malformed_packet && !read_hunter_sample(*malformed_packet));

    ++host.frame.sequence;
    host.frame.seconds = 10.1;
    host.frame.points[2][0] = points[0][0];
    host.actor.contacts[0] = {10.1, 295., 84., 8, VMOD_CONTACT_ACTIVE};
    const auto contact_only = hunter.sample(host.frame, host.actor, mesh, round, 4, ServerClockOffset{0.}, 10.1, false);
    CHECK(contact_only);
    const auto decoded = read_hunter_sample(*contact_only);
    CHECK(decoded && !decoded->combat && decoded->contacts.size() == 1 && decoded->contacts[0].tick == 8);
}

}

int main() {
    return run_tests({fallback_bindings_respect_hunter_role_and_custom_routing,
        legacy_sprint_grant_is_ignored,
        server_cancellation_releases_aim_and_allows_the_next_charge,
        confirmed_fire_keeps_the_normal_lowering_animation, crouch_edges_send_on_the_first_distinct_capture,
        hunter_combat_bounds_exclude_non_skeletal_model_points});
}