#include "protocol/activity_wire.hpp"
#include "replication/actor_skeleton.hpp"
#include "local_server.hpp"
#include "gameplay/scene_client.hpp"
#include "ui/hud/hunter_cooldown.hpp"
#include "../round_snapshot_fixture.hpp"

#include <chrono>
#include <limits>
#include <algorithm>
#include <thread>
#include <set>
#include <tuple>

using namespace multiplayer;
using namespace std::chrono_literals;

namespace {

constexpr std::uint16_t scene_server_port = MULTIPLAYER_SCENE_TEST_PORT;

void delayed_pongs_do_not_shift_the_round_clock() {
    ServerClock clock;
    CHECK(!clock.at(LocalTime{5.}));
    CHECK(std::abs(clock.observe({10.}, {10.02}, {100.01}) - .02) < .00001);
    CHECK(std::abs(clock.at({11.})->seconds - 101.) < .00001);
    CHECK(clock.observe({11.}, {11.4}, {102.}) > .3);
    CHECK(std::abs(clock.at({12.})->seconds - 102.) < .00001);
    CHECK(clock.observe({12.}, {12.018}, {102.11}) < .020);
    CHECK(std::abs(clock.at({13.})->seconds - 103.101) < .00001);
    CHECK(std::abs(clock.offset()->to_local({103.101}).seconds - 13.) < .00001);
    ServerClock rising;
    for (int ms = 20; ms <= 200; ++ms) {
        rising.observe({0.}, {ms / 1000.}, {10. + ms / 2000. + ms});
    }
    CHECK(std::abs(rising.offset()->seconds - 32.) < .00001);
    rising.observe({0.}, {.001}, {std::numeric_limits<double>::quiet_NaN()});
    rising.observe({0.}, {.019}, {20.0095});
    CHECK(std::abs(rising.offset()->seconds - 20.) < .00001);
    CHECK(native_elapsed_seconds(90) == 1.5);
}

void infection_pulses_keep_their_lifetime_across_clock_corrections() {
    InfectionPulses pulses;
    Json round{{"mode", "infection"}, {"phase", "stopping"}, {"round", 1},
               {"players", {{"1", {{"state", "running"}, {"infectious_at", 10.}}},
                            {"2", {{"state", "running"}, {"infected_by", "1"}, {"infectious_at", 10.75}}},
                            {"3", {{"state", "running"}, {"infected_by", "1"}, {"infectious_at", 9.75}}}}}};
    pulses.observe(round_fixture(round), 20., 10.30);
    CHECK(pulses.age(2, 20.) == 0.);
    CHECK(!pulses.age(1, 20.) && !pulses.age(3, 20.));
    pulses.observe(round_fixture(round), 20.1, 9.01);
    CHECK(pulses.age(2, 20.2).value_or(0.) > .19);
    CHECK(!pulses.age(3, 20.1));
    pulses.observe(round_fixture(round), 20.27, 10.10);
    CHECK(!pulses.age(2, 20.27));

    round["phase"] = "results";
    pulses.observe(round_fixture(round), 20.28, 10.11);
    CHECK(!pulses.age(2, 20.28));
    round["phase"] = "running";
    round["round"] = 2;
    round["players"]["2"]["infectious_at"] = 15.75;
    pulses.observe(round_fixture(round), 30., 14.99);
    CHECK(pulses.age(2, 30.) == 0.);
    CHECK(pulses.age(2, 30.1));
    pulses.observe({}, 30.11, 15.1);
    CHECK(!pulses.age(2, 30.11));
}

class GameHost {
public:
    explicit GameHost(std::string_view level = "DOWNTOWN_STORY_01") {
        api.abi_version = VMOD_ABI_VERSION;
        api.size = sizeof(api);
        api.context = this;
        api.set_trick_access = [](void* context, uint32_t enabled) -> vmod_status {
            auto& host = *static_cast<GameHost*>(context);
            if (host.fail_trick_access) return VMOD_START_FAILED;
            host.tricks_available = enabled != 0;
            return VMOD_OK;
        };
        api.capabilities = VMOD_CAP_TRICK_ACCESS | VMOD_CAP_TUTORIAL_SUPPRESSION;
        api.set_tutorial_suppression = [](void* context, uint32_t enabled) -> vmod_status {
            auto& host = *static_cast<GameHost*>(context);
            ++host.tutorial_requests;
            if (enabled && host.fail_enable) return VMOD_DUPLICATE;
            if (!enabled && host.fail_release) return VMOD_START_FAILED;
            host.suppressed = enabled != 0;
            return VMOD_OK;
        };
        api.log = [](void* context, vmod_string message) -> vmod_status {
            static_cast<GameHost*>(context)->logs.emplace_back(message.data, message.size);
            return VMOD_OK;
        };
        api.get_scene_actor = [](void*, vmod_scene_actor* actor) -> vmod_status {
            *actor = {};
            actor->can_disable_bot = true;
            return VMOD_OK;
        };
        api.get_scene_mesh = [](void*, uint32_t, vmod_scene_mesh*) -> vmod_status { return VMOD_NOT_FOUND; };
        api.set_scene_control = [](void*, uint64_t, uint32_t) -> vmod_status { return VMOD_OK; };
        api.scene_actor_action = [](void*, uint64_t, uint32_t) -> vmod_status { return VMOD_OK; };
        api.set_scene_camera = [](void*, uint64_t, const double*) -> vmod_status { return VMOD_OK; };
        api.draw_scene = [](void* context, const vmod_scene_draw* draw) -> vmod_status {
            auto& host = *static_cast<GameHost*>(context);
            ++host.draws;
            host.labels.clear();
            host.white_bars.clear();
            if (draw) for (const auto& polygon : std::span(draw->polygons, draw->polygon_count)) {
                if (polygon.count == 4 && std::ranges::all_of(polygon.rgba, [](float value) { return value == 1.f; })) {
                    std::array<vmod_draw_point, 4> bar{};
                    std::ranges::copy(std::span(draw->points + polygon.first, 4), bar.begin());
                    host.white_bars.push_back(bar);
                }
            }
            if (draw) for (uint32_t index = 0; index < draw->label_count; ++index)
                host.labels.emplace_back(draw->labels[index].text);
            return VMOD_OK;
        };
        api.get_scene_frame = [](void* context, vmod_scene_frame* frame) -> vmod_status {
            *frame = static_cast<GameHost*>(context)->frame;
            return VMOD_OK;
        };
        api.request_scene = [](void* context, uint64_t, uint32_t kind, vmod_string, vmod_token* token) -> vmod_status {
            auto& host = *static_cast<GameHost*>(context);
            if (kind == VMOD_SCENE_LOAD) {
                CHECK(host.suppressed);
                CHECK(host.tricks_available);
                ++host.loads;
            }
            *token = ++host.requests;
            return VMOD_OK;
        };
        api.poll_scene = [](void*, vmod_token, uint32_t* result) -> vmod_status {
            *result = VMOD_SCENE_READY;
            return VMOD_OK;
        };
        frame.generation = 1;
        frame.state = VMOD_SCENE_PLAYING;
        std::ranges::copy(std::string(level) + ".xml", frame.level);
    }

    void prepare_hunter(float x, int direction) {
        const std::array names{"NKnuckles_1", "NKnuckles_2", "NNeck", "NPivot", "NKnee_1", "NKnee_2",
            "NElbow_1", "NElbow_2", "NHeel_1", "NHead", "NHeadF", "NShoulder_1", "NWrist_1"};
        const std::array remaining_names{"NHip_1", "NHip_2", "NStomach", "NChest", "NShoulder_2",
            "NAnkle_1", "NAnkle_2", "NToe_1", "NToeTip_1", "NToeS_1", "NHeel_2", "NToe_2",
            "NToeTip_2", "NToeS_2", "NWrist_2", "NFingertips_1", "NKnucklesS_1", "NFingertips_2",
            "NKnucklesS_2", "NTop", "NChestS_1", "NChestS_2", "NStomachS_1", "NStomachS_2",
            "NChestF", "NStomachF", "NPelvisF", "NHeadS_1", "NHeadS_2"};
        constexpr std::array<Point, 13> points{{{70, -20}, {-10, -20}, {0, -50}, {0, 0}, {-10, 30}, {10, 30},
            {40, -20}, {-20, -20}, {-10, 60}, {0, -70}, {10, -70}, {10, -30}, {60, -20}}};
        mesh.revision = frame.mesh_revision = 1;
        mesh.point_count = frame.point_count = static_cast<uint32_t>(names.size() + remaining_names.size());
        frame.anchor[0] = x;
        frame.design[0] = 1000;
        frame.design[1] = 600;
        frame.transform[0] = frame.transform[3] = 1;
        std::ranges::copy(std::string_view("Jump"), frame.animation);
        for (std::size_t index = 0; index < names.size(); ++index) {
            std::ranges::copy(std::string_view(names[index]), mesh.names[index]);
            frame.points[index][0] = x + static_cast<float>(points[index][0] * direction);
            frame.points[index][1] = static_cast<float>(points[index][1]);
        }
        for (std::size_t index = 0; index < remaining_names.size(); ++index) {
            const auto point = names.size() + index;
            std::ranges::copy(std::string_view(remaining_names[index]), mesh.names[point]);
            frame.points[point][0] = x;
        }
        api.capabilities |= VMOD_CAP_INPUT | VMOD_CAP_HUNTER_EFFECTS;
        api.get_scene_mesh = [](void* context, uint32_t, vmod_scene_mesh* mesh) -> vmod_status {
            *mesh = static_cast<GameHost*>(context)->mesh;
            return VMOD_OK;
        };
        api.get_scene_actor = [](void* context, vmod_scene_actor* actor) -> vmod_status {
            const auto& host = *static_cast<GameHost*>(context);
            *actor = {};
            actor->can_disable_bot = actor->run_window = true;
            actor->flags = VMOD_CONTACT_ACTIVE;
            actor->contact_count = 1;
            actor->contacts[0].tick = static_cast<uint32_t>(host.frame.sequence);
            actor->contacts[0].seconds = host.frame.seconds;
            actor->contacts[0].x = host.frame.anchor[0];
            actor->contacts[0].y = host.frame.anchor[1];
            actor->contacts[0].flags = VMOD_CONTACT_ACTIVE;
            return VMOD_OK;
        };
        api.sample_input = [](void*, const vmod_input_request*, vmod_input_sample* input) -> vmod_status {
            *input = {};
            input->focused = true;
            return VMOD_OK;
        };
        api.routed_input = [](void* context, uint32_t* mode, uint32_t* actions) -> vmod_status {
            *mode = VMOD_INPUT_CUSTOM;
            *actions = static_cast<GameHost*>(context)->shoot ? VMOD_INPUT_SHOOT : 0;
            return VMOD_OK;
        };
        api.set_hunter_effects = [](void* context, uint64_t generation, uint64_t scope,
                                   const vmod_hunter_effect* data, uint32_t count) -> vmod_status {
            auto& host = *static_cast<GameHost*>(context);
            CHECK(count <= VMOD_HUNTER_EFFECT_LIMIT);
            if (!generation) {
                CHECK(!scope && !count);
                ++host.effect_releases;
                host.effects.clear();
                return VMOD_OK;
            }
            CHECK(scope);
            if (host.effect_failure) return VMOD_LIMIT;
            host.effects.assign(data, data + count);
            for (const auto& effect : host.effects) {
                CHECK(effect.actor && effect.epoch && effect.event);
                if (effect.flags & VMOD_HUNTER_EFFECT_SOUND) {
                    CHECK(host.sounds.emplace(scope, effect.actor, effect.event, effect.kind).second);
                    if (effect.kind == VMOD_HUNTER_CHARGE) ++host.charge_sounds;
                    else ++host.hit_sounds;
                }
            }
            return VMOD_OK;
        };
    }

    bool tricks_available{};
    bool fail_trick_access{};
    vmod_api api{};
    vmod_scene_frame frame{};
    vmod_scene_mesh mesh{};
    std::vector<vmod_hunter_effect> effects;
    std::optional<vmod_population> population;
    unsigned population_clears{};
    std::vector<std::string> labels;
    struct Marker {
        uint32_t count;
        std::array<float, 4> color;
        std::array<vmod_draw_point, 4> points;
    };
    std::vector<Marker> markers;
    std::vector<std::array<vmod_draw_point, 4>> white_bars;
    std::vector<PlayerId> drawn_players;
    std::vector<float> player_opacities;
    std::set<std::tuple<uint64_t, uint32_t, uint32_t, uint32_t>> sounds;
    unsigned charge_sounds{}, hit_sounds{}, effect_releases{};
    bool saw_cooldown{};
    bool effect_failure{};
    bool shoot{};
    bool crouch_key{};
    std::optional<float> local_head;
    std::map<PlayerId, float> remote_heads;
    unsigned loads{}, requests{}, draws{};
    bool suppressed{}, fail_release{}, fail_enable{};
    unsigned tutorial_requests{};
    std::vector<std::string> logs;
    std::vector<unsigned> population_updates;
};

class Session {
public:
    explicit Session(std::string_view level = "DOWNTOWN_STORY_01") : game(level), client(game.api, localization, worker) {}
    ~Session() {
        game.fail_release = false;
        client.reset();
        worker.stop();
    }

    void start(const std::filesystem::path& executable, std::string_view role,
               std::string_view address = "127.0.0.1:39366") {
        worker.start(executable, control({{"type", "attach"}, {"role", role},
            {"address", address}, {"name", "Scene integration test"}}));
    }

    void tick(double now) {
        ++game.frame.sequence;
        game.frame.seconds = now;
        client.poll(now);
        client.tick(game.frame, now);
    }

    GameHost game;
    vmod::Localization localization;
    WorkerLink worker;
    SceneClient client;
};

int population_worker(PipeReader& reader, HANDLE input, HANDLE output) {
    unsigned stage = 0;
    while (true) {
        if (stage && !reader.next(input)) {
            if (reader.closed()) return 0;
            std::this_thread::sleep_for(2ms);
            continue;
        }
        const auto send = [&](const Json& value) { CHECK(write_packet(output, control(value))); };
        const auto counts = [&](unsigned generation, unsigned revision, unsigned players) {
            send({{"type", "population"}, {"activity_generation", generation}, {"revision", revision},
                  {"levels", Json::array({Json::array({0, players})})}});
        };
        const auto snapshot = [&](unsigned generation, unsigned revision, std::string_view mode, bool complete = true) {
            auto state = round_wire_fixture({{"mode", mode}, {"phase", "running"}, {"round", 1}, {"revision", revision}});
            if (!complete) state.erase("players");
            send({{"type", "one_life"}, {"activity_generation", generation}, {"state", std::move(state)}});
        };
        if (stage == 0) {
            send({{"type", "welcome"}, {"player", 2}, {"nickname", "Runner.1"},
                  {"server_session", true}, {"activity_generation", 0}});
            counts(0, 50, 7);
            snapshot(0, 50, "one_life");
        } else {
            send({{"type", "activity"}, {"scope", stage == 1 ? 2 : 0},
                  {"kind", stage == 1 ? "match" : "menu"}, {"activity_generation", stage}});
            counts(stage, 1, stage == 1 ? 2 : 3);
            counts(stage - 1, 51, 9);
            if (stage == 1) {
                snapshot(1, 2, "team");
                snapshot(1, 1, "hunter");
                snapshot(1, 52, "infection", false);
            }
            snapshot(stage - 1, 51, "one_life");
        }
        send({{"type", "bridge_status"}, {"text", "population-stage-" + std::to_string(stage)}});
        ++stage;
    }
}

void population_and_round_revisions_restart_with_each_activity(const std::filesystem::path& executable) {
    Session session;
    session.game.api.capabilities |= VMOD_CAP_POPULATION;
    session.game.api.set_population = [](void* context, const vmod_population* value) -> vmod_status {
        auto& game = *static_cast<GameHost*>(context);
        if (value) game.population = *value;
        else {
            game.population.reset();
            ++game.population_clears;
        }
        return VMOD_OK;
    };
    session.worker.start(executable, control({{"type", "attach"}, {"role", "population"}}));
    for (unsigned stage = 0; stage < 3; ++stage) {
        if (stage) CHECK(session.worker.send(control({{"type", "next"}})));
        const auto deadline = std::chrono::steady_clock::now() + 3s;
        const auto status = "population-stage-" + std::to_string(stage);
        while (session.client.status() != status && std::chrono::steady_clock::now() < deadline) {
            session.client.poll(static_cast<double>(stage));
            std::this_thread::sleep_for(2ms);
        }
        CHECK(session.client.status() == status);
        const auto roster = session.client.roster();
        CHECK(!roster.empty() && roster.front().starts_with("Runner.1 (You)"));
        CHECK(session.game.population && session.game.population->levels[0] == (stage == 0 ? 7 : stage == 1 ? 2 : 3));
        CHECK(session.game.population_clears == stage + 1);
        CHECK(session.client.room_mode() == (stage == 0 ? "one_life" : stage == 1 ? "team" : ""));
    }
}

void menu_return_preserves_the_worker_and_player_identity(const std::filesystem::path& worker,
                                                         const std::filesystem::path& server_executable) {
    testing::LocalServer server(server_executable, scene_server_port);
    Session host, guest;
    const auto start = std::chrono::steady_clock::now();
    const auto until = [&](auto ready) {
        const auto deadline = std::chrono::steady_clock::now() + 5s;
        while (!ready()) {
            CHECK(std::chrono::steady_clock::now() < deadline);
            const auto now = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
            host.tick(now);
            guest.tick(now);
            std::this_thread::sleep_for(2ms);
        }
    };
    host.start(worker, "local", server.address());
    until([&] { return host.client.player() != 0; });
    guest.start(worker, "local", server.address());
    until([&] { return guest.client.player() != 0 && host.client.roster().size() == 2; });
    const auto host_id = host.client.player();
    const auto guest_id = guest.client.player();
    for (unsigned cycle = 0; cycle != 3; ++cycle) {
        host.game.frame.state = guest.game.frame.state = VMOD_SCENE_MENU;
        ++host.game.frame.generation;
        ++guest.game.frame.generation;
        host.tick(10. + cycle);
        guest.tick(10. + cycle);
        CHECK(!host.game.tricks_available && !guest.game.tricks_available);
        CHECK(host.worker.live() && guest.worker.live());
        CHECK(host.client.player() == host_id && guest.client.player() == guest_id);
        host.game.frame.state = guest.game.frame.state = VMOD_SCENE_PLAYING;
        ++host.game.frame.generation;
        ++guest.game.frame.generation;
        host.tick(10.1 + cycle);
        guest.tick(10.1 + cycle);
        CHECK(host.worker.live() && guest.worker.live());
        CHECK(host.client.player() == host_id && guest.client.player() == guest_id);
    }
    guest.client.leave(13.);
    until([&] { return !guest.worker.live(); });
    CHECK(!guest.client.player() && host.worker.live() && host.client.player() == host_id);
}

constexpr unsigned backlog_messages = 127;

std::optional<std::string> next_packet(PipeReader& reader, HANDLE input) {
    while (!reader.closed()) {
        if (auto packet = reader.next(input)) return packet;
        std::this_thread::sleep_for(2ms);
    }
    return {};
}

void send_load(HANDLE output, unsigned sequence) {
    const Json mode{{"mode", "team"}, {"phase", "preparing"}, {"round", sequence},
                    {"players", {{"2", {{"state", "waiting"}, {"connected", true}}}}}};
    CHECK(write_packet(output, control({{"type", "one_life"}, {"state", round_wire_fixture(mode)}})));
    CHECK(write_packet(output, control({{"type", "load_level"}, {"level", "DOWNTOWN_STORY_01"}, {"sequence", sequence}})));
}

void send_peer(HANDLE output, std::string name) {
    PlayerState peer;
    peer.name = std::move(name);
    peer.menu = true;
    CHECK(write_packet(output, control({{"type", "peer"}, {"player", 1}, {"state", write_state(peer)}})));
}

int remote_draw_worker(PipeReader& reader, HANDLE input, HANDLE output) {
    const auto send = [&](const Json& value) { CHECK(write_packet(output, control(value))); };
    send({{"type", "welcome"}, {"player", 2}});
    PlayerState peer;
    peer.name = "Remote runner";
    peer.level = "downtown_story_01.xml|player";
    peer.epoch = 1;
    peer.mesh = {{"count", actor_skeleton.size()}, {"node_names", actor_skeleton},
                 {"triangles", {{0, 1, 2}}}, {"capsules", Json::array()}};
    const auto state = write_state(peer);
    const auto accepted = read_state(state);
    CHECK(accepted);
    for (const auto id : {PlayerId{1}, PlayerId{3}}) send({{"type", "peer"}, {"player", id}, {"state", state}});

    const auto pose = [&](PlayerId id, unsigned sequence, double stamp) {
        Pose sample{.player = id, .epoch = 1, .sequence = sequence, .stamp = stamp,
                    .level = accepted->level_hash, .mesh = accepted->mesh_hash,
                    .anchor = {id * 100., id == 1 ? 200. : 0.}};
        sample.vertices.resize(actor_skeleton.size(), sample.anchor);
        sample.depths.resize(actor_skeleton.size());
        const auto packet = encode_pose(sample);
        CHECK(packet && write_packet(output, *packet));
    };

    unsigned stage = 0;
    while (const auto packet = next_packet(reader, input)) {
        const auto request = read_control(*packet);
        if (!request || request->value("type", Json{}) != "remote_draw_step") continue;
        ++stage;
        send({{"type", "one_life"}, {"state", request->at("state")}});
        const auto stamp = request->at("stamp").get<double>();
        for (const auto& id : request->at("poses")) pose(id.get<PlayerId>(), stage, stamp);
        send({{"type", "bridge_status"}, {"text", "remote-draw-" + std::to_string(stage)}});
    }
    return 0;
}

int opacity_worker(PipeReader& reader, HANDLE input, HANDLE output) {
    const auto send = [&](const Json& message) { CHECK(write_packet(output, control(message))); };
    send({{"type", "welcome"}, {"player", 2}});
    for (const PlayerId id : {PlayerId{1}, PlayerId{3}}) {
        PlayerState peer;
        peer.name = "Runner " + std::to_string(id);
        peer.level = "downtown_story_01.xml|player";
        peer.epoch = 1;
        peer.mesh = Json{{"count", 3}, {"triangles", {{0, 1, 2}}}, {"capsules", Json::array()}};
        const auto state = read_state(write_state(peer));
        CHECK(state);
        send({{"type", "peer"}, {"player", id}, {"state", write_state(*state)}});
        const auto pose = encode_pose(Pose{id, 1, 1, 0., state->level_hash, state->mesh_hash,
            {0., 0.}, {{0., 0.}, {1., 0.}, {1., 1.}}, {}});
        CHECK(pose && write_packet(output, *pose));
    }
    while (const auto packet = next_packet(reader, input)) {
        const auto command = read_control(*packet);
        if (!command || command->value("type", "") != "test_opacity") continue;
        send({{"type", "one_life"}, {"state", command->at("state")}});
        send({{"type", "bridge_status"}, {"text", command->at("step")}});
    }
    return 0;
}

int pause_worker(PipeReader& reader, HANDLE input, HANDLE output) {
    const auto send = [&](const Json& message) { CHECK(write_packet(output, control(message))); };
    send({{"type", "welcome"}, {"player", 2}});
    PlayerState peer;
    peer.level = "downtown_story_01.xml|player";
    peer.epoch = 1;
    peer.mesh = Json{{"count", 3}, {"triangles", {{0, 1, 2}}}, {"capsules", Json::array()}};
    while (const auto packet = next_packet(reader, input)) {
        const auto command = read_control(*packet);
        if (!command) continue;
        if (command->value("type", "") == "state") {
            send({{"type", "lobby_state"}, {"local", command->at("state")}});
        } else if (command->value("type", "") == "test_pause") {
            peer.paused = command->at("paused").get<bool>();
            auto state = read_state(write_state(peer));
            CHECK(state);
            const auto pose = encode_pose(Pose{1, 1, command->at("step").get<unsigned>(),
                command->at("time").get<double>(), state->level_hash, state->mesh_hash,
                {200., 300.}, {{200., 300.}, {201., 300.}, {201., 301.}}, {}});
            CHECK(pose);
            if (state->paused) state->pause_pose = decode_pose(*pose);
            send({{"type", "peer"}, {"player", 1}, {"state", write_state(*state)}});
            if (!state->paused && command->value("hold_resume", false)) {
                auto delayed = *decode_pose(*pose);
                delayed.sequence = 1;
                delayed.anchor = {100., 100.};
                CHECK(write_packet(output, *encode_pose(delayed)));
            } else if (!state->paused) CHECK(write_packet(output, *pose));
            send({{"type", "one_life"}, {"state", round_wire_fixture({{"mode", command->at("mode")},
                {"phase", "idle"}, {"round", 0}, {"revision", command->at("step")},
                {"simulation", {{"resources", "0123456789abcdef0123456789abcdef"}, {"required", true}}}})}});
            send({{"type", "bridge_status"}, {"text", std::to_string(command->at("step").get<unsigned>())}});
        }
    }
    return 0;
}

int scripted_worker() {
    PipeReader reader;
    const auto input = GetStdHandle(STD_INPUT_HANDLE);
    const auto output = GetStdHandle(STD_OUTPUT_HANDLE);
    const auto packet = next_packet(reader, input);
    CHECK(packet);
    const auto attach = read_control(*packet);
    CHECK(attach);
    const auto role = attach->at("role").get<std::string>();
    if (role == "pause") return pause_worker(reader, input, output);
    if (role == "opacity") return opacity_worker(reader, input, output);
    if (role == "population") return population_worker(reader, input, output);
    if (role == "remote_draw") return remote_draw_worker(reader, input, output);
    if (role == "cancel_notice") {
        CHECK(write_packet(output, control({{"type", "welcome"}, {"player", 2}})));
        while (const auto next = next_packet(reader, input)) {
            const auto body = read_control(*next);
            if (!body) continue;
            const auto type = body->value("type", std::string{});
            if (type == "cancel_snapshot") {
                const auto snapshot = round_wire_fixture({{"mode", "team"}, {"phase", "cancelled"},
                    {"round", 1}, {"revision", body->at("revision")},
                    {"match", {{"id", body->at("id")}, {"mode", "team"}, {"phase", "cancelled"},
                               {"error", "Participants did not confirm the stage presentation."}}}});
                CHECK(write_packet(output, control({{"type", "one_life"}, {"state", snapshot}})));
            } else if (type == "post_match_done") {
                CHECK(write_packet(output, control(*body)));
            }
            CHECK(write_packet(output, control({{"type", "lobby_state"}, {"marker", type}})));
        }
        return 0;
    }
    if (role == "stall_load") {
        const auto send = [&](const Json& message) {
            const auto packet = activity_control(4, message);
            CHECK(packet && write_packet(output, *packet));
        };
        CHECK(write_packet(output, control({{"type", "welcome"}, {"player", 2}, {"server_session", true},
                                            {"activity_generation", 0}})));
        send({{"type", "activity"}, {"scope", 2}, {"kind", "match"}});
        send({{"type", "one_life"}, {"state", round_wire_fixture({{"mode", "team"}, {"phase", "preparing"},
            {"round", 42}, {"players", {{"2", {{"state", "waiting"}, {"connected", true}}}}}})}});
        send({{"type", "load_level"}, {"level", "DOWNTOWN_STORY_01"}, {"sequence", 42}});
    } else if (role != "stall_attach") {
        CHECK(write_packet(output, control({{"type", "welcome"}, {"player", 2}})));
    }
    if (role == "stall_attach" || role == "stall_load") {
        Sleep(INFINITE);
        return 1;
    }
    if (role == "measure") {
        const auto backlog = control({{"type", "bridge_status"}, {"text", "Backlog"}, {"data", std::string(24000, 'x')}});
        for (unsigned index = 1; index < backlog_messages; ++index) CHECK(write_packet(output, backlog));
        CHECK(write_packet(output, control({{"type", "bridge_status"}, {"text", "Backlog complete"}})));
    }
    if (role == "bounded") {
        for (unsigned revision = 1; revision <= backlog_messages; ++revision) {
            CHECK(write_packet(output, control({{"type", "population"}, {"revision", revision},
                {"levels", Json::array({Json::array({0, revision})})}})));
        }
    }
    if (role == "reconnect") {
        send_peer(output, "Old host");
        while (const auto request = next_packet(reader, input)) {
            if (const auto body = read_control(*request); body && body->value("type", Json{}) == "test_reconnect") break;
        }
        send_load(output, 90);
        CHECK(write_packet(output, control({{"type", "bridge_reconnecting"}})));
        send_load(output, 91);
        send_peer(output, "Obsolete host");
        CHECK(write_packet(output, control({{"type", "welcome"}, {"player", 2}})));
        send_peer(output, "New host");
        while (const auto request = next_packet(reader, input)) {
            if (const auto body = read_control(*request); body && body->value("type", Json{}) == "test_exit") break;
        }
        CHECK(write_packet(output, control({{"type", "bridge_status"}, {"terminal", true}, {"text", "Test worker exited"}, {"reason", "room_full"}})));
        return 0;
    }
    while (next_packet(reader, input)) {}
    return 0;
}

void await(auto condition, auto advance) {
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    while (!condition()) {
        CHECK(std::chrono::steady_clock::now() < deadline);
        advance();
        std::this_thread::sleep_for(2ms);
    }
}

void free_roam_pause_marker_does_not_require_names(const std::filesystem::path& executable) {
    Session session;
    session.game.prepare_hunter(0, 1);
    session.start(executable, "pause");
    unsigned step = 0;
    double now = 1.;
    const auto advance = [&] { session.tick(now); };
    const auto show = [&](bool paused, std::string_view mode, bool hold_resume = false) {
        ++step;
        CHECK(session.worker.send(control({{"type", "test_pause"}, {"paused", paused}, {"mode", mode},
            {"step", step}, {"time", now}, {"hold_resume", hold_resume}})));
        await([&] { return session.client.status() == std::to_string(step); }, advance);
        advance();
    };
    show(true, "free_roam");
    CHECK(session.game.white_bars.size() == 2);
    CHECK(session.game.labels.empty());
    const auto scale = hud_scale(session.game.frame.design[0], session.game.frame.design[1]);
    CHECK(session.game.white_bars[0][0].x == 200.f - 6.f * scale
        && session.game.white_bars[1][0].x == 200.f + 2.f * scale);
    CHECK(session.game.white_bars[0][0].y < 300.f);
    now += 1.;
    advance();
    CHECK(session.game.white_bars.size() == 2);
    CHECK(session.client.debug_state(now).at("replicas").at(0).at("visible_anchor") == Json({200., 300.}));
    now += 4.;
    advance();
    CHECK(session.game.white_bars.size() == 2);
    show(false, "free_roam", true);
    CHECK(session.game.white_bars.empty());
    CHECK(session.client.debug_state(now).at("replicas").at(0).at("visible_anchor") == Json({200., 300.}));
    now += .05;
    advance();
    CHECK(session.client.debug_state(now).at("replicas").at(0).at("visible_anchor") == Json({200., 300.}));
    show(false, "free_roam");
    show(true, "one_life");
    CHECK(session.game.white_bars.empty());
    show(true, "free_roam");
    CHECK(session.game.white_bars.size() == 2);
    Json local;
    const auto observe_local = [&](bool paused) {
        await([&] {
            for (const auto& message : session.client.take_menu_messages()) {
                const auto state = message.contains("local") ? read_state(message.at("local")) : std::nullopt;
                if (state && state->paused == paused) {
                    local = message.at("local");
                    return true;
                }
            }
            return false;
        }, advance);
    };
    observe_local(false);
    const auto epoch = local.at("epoch");
    session.game.frame.state = VMOD_SCENE_PAUSED;
    observe_local(true);
    CHECK(local.at("epoch") == epoch);
    CHECK(local.contains("pause_pose"));
    session.game.frame.state = VMOD_SCENE_PLAYING;
    observe_local(false);
    CHECK(local.at("epoch") == epoch);
    CHECK(!local.contains("pause_pose"));
    session.game.frame.state = VMOD_SCENE_PAUSED;
    session.game.frame.anchor[0] = std::numeric_limits<float>::infinity();
    observe_local(true);
    CHECK(session.client.player() != 0);
    CHECK(session.client.debug_state(now).at("pose_submissions").at("pause_snapshot_fallbacks") == 1);
    CHECK(std::ranges::any_of(session.game.logs, [](const auto& line) { return line.find("not encodable") != std::string::npos; }));
    session.client.reset();
    CHECK(session.game.white_bars.empty());
}

void infection_speed_markers(const std::filesystem::path& executable) {
    Session session;
    auto& frame = session.game.frame;
    frame.point_count = 1;
    frame.design[0] = 1024;
    frame.design[1] = 768;
    frame.transform[0] = frame.transform[3] = 1;
    frame.transform[4] = 250;
    frame.transform[5] = -300;
    frame.anchor[0] = 200;
    session.game.api.draw_scene = [](void* context, const vmod_scene_draw* draw) -> vmod_status {
        auto& markers = static_cast<GameHost*>(context)->markers;
        markers.clear();
        if (draw) for (const auto& polygon : std::span(draw->polygons, draw->polygon_count)) {
            if (polygon.count != 3 && polygon.count != 4) continue;
            const auto& first = draw->points[polygon.first];
            if (first.y > -131 || first.y < -153) continue;
            if (std::abs(first.x) >= 18 && std::abs(first.x - 200) >= 18) continue;
            GameHost::Marker marker{polygon.count};
            std::ranges::copy(polygon.rgba, marker.color.begin());
            std::ranges::copy(std::span(draw->points + polygon.first, polygon.count), marker.points.begin());
            markers.push_back(marker);
        }
        return VMOD_OK;
    };
    session.start(executable, "opacity");
    unsigned revision = 0;
    double local_bonus = .2;
    const auto draw = [&](double now, double bonus, bool ally = false, bool survivor = false,
                          std::string_view phase = "running") {
        const auto step = "speed-" + std::to_string(++revision);
        const auto state = round_wire_fixture({{"mode", "infection"}, {"phase", phase}, {"round", 1},
            {"revision", revision}, {"speed_bonus", .1},
            {"players", {{"1", {{"state", "running"}, {"role", survivor ? "runner" : "infected"}, {"run_bonus", bonus}}},
                         {"2", {{"state", "running"}, {"role", ally ? "infected" : "runner"}, {"run_bonus", local_bonus}}}}}});
        CHECK(session.worker.send(control({{"type", "test_opacity"}, {"state", state}, {"step", step}})));
        const auto deadline = std::chrono::steady_clock::now() + 3s;
        while (session.client.status() != step && std::chrono::steady_clock::now() < deadline) {
            session.client.poll(now);
            std::this_thread::sleep_for(2ms);
        }
        CHECK(session.client.status() == step);
        session.game.markers.clear();
        session.tick(now);
    };
    const auto& markers = session.game.markers;
    draw(1.17, 0.);
    CHECK(markers.size() == 1 && markers.front().count == 3);
    const auto red = markers.front().color;
    CHECK(red[0] == 1.f && red[1] < 1.f && red[2] < 1.f);
    draw(1.19, .1);
    CHECK(markers.size() == 5 && markers[0].color == red);
    CHECK(markers[1].color[3] > 0.f && markers[1].color[3] < .05f);
    draw(1.35, .1);
    CHECK(markers.size() == 5);
    for (unsigned i = 1; i < markers.size(); ++i) {
        CHECK(markers[i].count == 4);
        CHECK(std::equal(red.begin(), red.begin() + 3, markers[i].color.begin()));
        CHECK(markers[i].color[3] >= .35f && markers[i].color[3] <= 1.f);
    }
    CHECK(markers[1].points[0].x > markers[1].points[2].x);
    CHECK(markers[1].points[0].x < markers[3].points[0].x);
    CHECK(markers[1].color[3] > markers[3].color[3]);
    draw(1.575, .1);
    CHECK(markers.size() == 5 && markers[1].color[3] < markers[3].color[3]);
    const auto first_tip = markers[1].points[0].x;
    draw(1.6, .2);
    CHECK(markers.size() == 7);
    CHECK(markers[5].color[3] > 0.f && markers[5].color[3] < .1f);
    CHECK(markers[1].points[0].x < first_tip && markers[1].points[0].x > first_tip - 1.f);
    draw(1.74, .2);
    CHECK(markers.size() == 7 && markers[5].color[3] >= .35f);
    CHECK(markers[1].points[0].x == first_tip - 4.5f);
    draw(1.8, -.1);
    CHECK(markers.size() == 5);
    CHECK(markers[1].points[0].x < markers[1].points[2].x);
    CHECK(markers[1].points[0].x > markers[3].points[0].x);
    CHECK(markers[1].color[3] < markers[3].color[3]);
    frame.transform[4] = 4;
    draw(1.81, -.1);
    CHECK(markers.size() == 1 && markers.front().count == 3);
    frame.transform[4] = 250;
    draw(1.83, 0.);
    CHECK(markers.size() == 5 && markers[0].color == red);
    CHECK(markers[1].points[0].x < markers[1].points[2].x);
    const auto check_white = [&] {
        for (const auto& marker : markers) {
            const auto brightness = marker.count == 3 ? 1.f : marker.color[3];
            CHECK(brightness > 0.f && brightness <= 1.f);
            CHECK(std::ranges::all_of(marker.color, [=](float channel) { return channel == brightness; }));
        }
    };
    draw(1.85, .1, true);
    CHECK(markers.size() == 11 && markers[6].count == 3);
    check_white();
    CHECK(markers[7].color[0] < markers[9].color[0]);
    const auto ally_brightness = markers[7].color[0];
    draw(1.86, .1, true);
    CHECK(markers.size() == 11 && markers[7].color[0] > ally_brightness);
    check_white();
    draw(1.87, .2, true, true);
    CHECK(markers.size() == 7);

    const auto own = [&](double now, double bonus) {
        local_bonus = bonus;
        draw(now, 0., true, true);
        check_white();
    };
    own(2.09, .2);
    CHECK(markers.size() == 6);
    own(2.25, 0.);
    CHECK(markers.size() == 6 && std::abs(markers[0].color[3] - .5f) < .001f);
    own(2.26, .2);
    CHECK(markers.size() == 6 && markers[0].color[3] > .5f && markers[0].color[3] < .65f);
    for (unsigned i = 1; i <= 12; ++i) {
        own(2.26 + .016 * i, i % 2 ? 0. : .2);
        CHECK(markers.size() == 6 && markers[0].color[3] > .15f);
    }
    own(2.64, .2);
    own(2.97, 0.);
    CHECK(markers.empty());
    own(3., .2);
    CHECK(markers.size() == 6 && markers[0].color[3] < .1f);
    draw(3.01, .2, true, false, "results");
    CHECK(markers.empty());
    own(3.02, 0.);
    CHECK(markers.empty());
    own(3.15, .2);
    CHECK(markers.size() == 6 && markers[0].color[0] > markers[2].color[0]);
    own(3.375, .2);
    CHECK(markers.size() == 6 && markers[2].color[0] > markers[0].color[0]);
    own(3.6, .2);
    CHECK(markers.size() == 6 && markers[4].color[0] > markers[2].color[0]);
    own(4.05, -.1);
    CHECK(markers.size() == 4 && markers[0].points[0].x > markers[2].points[0].x);
    CHECK(markers[0].color[0] > markers[2].color[0]);
    own(4.275, -.1);
    CHECK(markers.size() == 4 && markers[0].color[0] < markers[2].color[0]);
}

void nearby_opacity_tracks_pursuer_roles(const std::filesystem::path& executable) {
    Session session;
    session.game.frame.point_count = 1;
    session.game.frame.design[0] = 1000;
    session.game.frame.design[1] = 600;
    session.game.frame.transform[0] = session.game.frame.transform[3] = 1;
    session.game.api.capabilities |= VMOD_CAP_PLAYER_OPACITY | VMOD_CAP_SCENE_OPACITY;
    session.game.api.draw_styled_scene_with_polygon_opacities = [](void* context, const vmod_scene_draw*,
        const vmod_draw_label_style*, const vmod_polygon_opacity* groups, uint32_t count) -> vmod_status {
        auto& host = *static_cast<GameHost*>(context);
        host.player_opacities.clear();
        for (const auto& group : std::span(groups, count)) host.player_opacities.push_back(group.opacity);
        return VMOD_OK;
    };
    session.game.api.draw_styled_scene_with_opacity = [](void* context, const vmod_scene_draw*,
        const vmod_draw_label_style*, uint32_t count, float opacity) -> vmod_status {
        static_cast<GameHost*>(context)->player_opacities.assign(count, opacity);
        return VMOD_OK;
    };
    PlayerOpacity preferences{{50, 100, 100, 80, 80}};
    session.client.player_opacity(preferences);
    session.worker.start(executable, control({{"type", "attach"}, {"role", "opacity"}}));

    unsigned revision = 0;
    const auto draw = [&](std::string_view mode, std::string_view first_role, std::string_view second_role,
                          std::string_view first_state = "running") {
        const auto step = "opacity-" + std::to_string(++revision);
        const auto state = round_wire_fixture({{"mode", mode}, {"phase", "countdown"}, {"round", 1},
            {"revision", revision}, {"hunter", 1},
            {"players", {{"1", {{"state", first_state}, {"role", first_role}}},
                         {"3", {{"state", "running"}, {"role", second_role}}}}}});
        CHECK(session.worker.send(control({{"type", "test_opacity"}, {"state", state}, {"step", step}})));
        const auto deadline = std::chrono::steady_clock::now() + 3s;
        while (session.client.status() != step && std::chrono::steady_clock::now() < deadline) {
            session.client.poll(1.);
            std::this_thread::sleep_for(2ms);
        }
        CHECK(session.client.status() == step);
        session.game.player_opacities.clear();
        session.tick(1. + revision * .01);
        return session.game.player_opacities;
    };
    CHECK((draw("hunter", "hunter", "runner", "waiting") == std::vector{.4f}));
    CHECK((draw("hunter", "hunter", "runner") == std::vector{.8f, .4f}));
    CHECK((draw("infection", "infected", "runner") == std::vector{.8f, .4f}));
    CHECK((draw("infection", "infected", "infected") == std::vector{.8f, .8f}));
    preferences.exclude_pursuers = false;
    session.client.player_opacity(preferences);
    CHECK((draw("infection", "infected", "infected") == std::vector{.4f, .4f}));
    preferences.fade_nearby = false;
    session.client.player_opacity(preferences);
    CHECK((draw("infection", "infected", "runner") == std::vector{.8f, .8f}));
}

void queued_poses_keep_their_arrival_time(const std::filesystem::path& executable) {
    Session session;
    session.start(executable, "opacity");
    await([&] {
        const auto queue = session.worker.queue_diagnostics();
        return queue.controls == 3 && queue.poses == 2;
    }, [] {});
    std::this_thread::sleep_for(100ms);
    await([&] {
        const auto state = session.client.debug_state(10.);
        const auto& replicas = state.at("replicas");
        return replicas.size() == 2 && std::ranges::all_of(replicas, [](const Json& replica) {
            return replica.at("accepted") == 1;
        });
    }, [&] { session.client.poll(10.); });
    const auto state = session.client.debug_state(10.);
    CHECK(state.at("worker_queue").at("maximum_residence_ms").get<double>() >= 80.);
    for (const auto& replica : state.at("replicas")) {
        CHECK(replica.at("arrival_age_ms").get<double>() >= 80.);
        CHECK(replica.at("rejected") == 0);
    }
}

void remote_models_follow_round_presentation(const std::filesystem::path& executable) {
    Session session;
    session.game.frame.design[0] = 1000;
    session.game.frame.design[1] = 600;
    session.game.api.capabilities |= VMOD_CAP_NATIVE_ACTORS;
    session.game.api.draw_remote_actors = [](void* context, uint64_t generation, const vmod_remote_actor* actors,
                                            uint32_t count) -> vmod_status {
        auto& drawn = static_cast<GameHost*>(context)->drawn_players;
        CHECK(count ? generation != 0 : generation == 0);
        drawn.clear();
        for (auto index = 0u; index < count; ++index) drawn.push_back(static_cast<PlayerId>(actors[index].player));
        return VMOD_OK;
    };
    session.start(executable, "remote_draw");
    unsigned stage = 0;
    Json round = round_wire_fixture({{"mode", "infection"}, {"round", 1}});
    const auto step = [&](double now, std::string_view phase, std::string_view first, std::string_view third,
                          std::vector<PlayerId> poses) {
        round["revision"] = ++stage;
        round["phase"] = phase;
        round["players"]["1"]["state"] = first;
        round["players"]["3"]["state"] = third;
        CHECK(session.worker.send(control({{"type", "remote_draw_step"}, {"state", round}, {"poses", poses}, {"stamp", now}})));
        const auto status = "remote-draw-" + std::to_string(stage);
        await([&] { return session.client.status() == status; }, [&] { session.tick(now); });
    };

    step(1., "running", "running", "running", {1, 3});
    CHECK((session.game.drawn_players == std::vector<PlayerId>{1, 3}));
    step(1.1, "running", "finished", "running", {1, 3});
    CHECK(session.game.drawn_players == std::vector<PlayerId>{3});
    step(1.2, "stopping", "finished", "survived", {3});
    CHECK(session.game.drawn_players == std::vector<PlayerId>{3});
    step(2.1, "stopping", "finished", "survived", {});
    CHECK(session.game.drawn_players.empty());
    step(2.2, "results", "finished", "survived", {3});
    CHECK(session.game.drawn_players.empty());

    round["round"] = 2;
    round["simulation"] = {{"resources", "0123456789abcdef0123456789abcdef"}, {"required", true}};
    step(3., "running", "running", "running", {1, 3});
    CHECK((session.game.drawn_players == std::vector<PlayerId>{1, 3}));
    step(3.1, "stopping", "finished", "survived", {1, 3});
    CHECK((session.game.drawn_players == std::vector<PlayerId>{1, 3}));
    step(4.2, "results", "finished", "survived", {});
    CHECK((session.game.drawn_players == std::vector<PlayerId>{1, 3}));
    round["players"]["3"]["connected"] = false;
    step(4.3, "results", "finished", "survived", {});
    CHECK(session.game.drawn_players == std::vector<PlayerId>{1});
    ++session.game.frame.generation;
    session.tick(4.4);
    CHECK(session.game.drawn_players.empty());

    round["round"] = 3;
    round["players"]["3"]["connected"] = true;
    step(5., "running", "running", "running", {1, 3});
    CHECK((session.game.drawn_players == std::vector<PlayerId>{1, 3}));
    step(5.1, "running", "dead", "running", {3});
    CHECK(session.game.drawn_players == std::vector<PlayerId>{3});
    step(5.2, "results", "dead", "finished", {});
    CHECK(session.game.drawn_players == std::vector<PlayerId>{3});
    round["round"] = 4;
    step(5.3, "results", "dead", "finished", {});
    CHECK(session.game.drawn_players.empty());
}

Json await_menu_message(Session& session, std::string_view type, auto advance, auto accept) {
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    Json observed = Json::array();
    for (;;) {
        for (auto& message : session.client.take_menu_messages()) {
            if (message.value("type", Json{}) == Json(type) && accept(message)) return message;
            observed.push_back(message);
            if (observed.size() > 4) observed.erase(observed.begin());
        }
        if (std::chrono::steady_clock::now() >= deadline) {
            throw std::runtime_error("Timed out waiting for " + std::string(type) + "; status: "
                + std::string(session.client.status()) + "; observed: " + observed.dump());
        }
        advance();
        std::this_thread::sleep_for(2ms);
    }
}

bool open_lobby(const Json& message) { return message.value("lobby", Json{}).is_object(); }

void start_existing_lobby(Session& owner, Session& guest, const Json& lobby, auto advance, bool returning = false) {
    await([&] { return owner.client.activity_scope() == 1 && guest.client.activity_scope() == 1; }, advance);
    if (returning) {
        for (auto* member : {&owner, &guest}) {
            static_cast<void>(await_menu_message(*member, "lobby_state", advance, [&](const Json& message) {
                return open_lobby(message)
                    && message.at("lobby").at("id") == lobby.at("id")
                    && !message.at("lobby").value("playing", true);
            }));
        }
    }
    for (auto* member : {&owner, &guest}) {
        CHECK(member->worker.send(control({{"type", "lobby_ready"}, {"lobby", lobby.at("id")},
            {"settings_revision", lobby.at("settings_revision")}, {"ready", true}})));
    }
    static_cast<void>(await_menu_message(owner, "lobby_state", advance, [&](const Json& message) {
        if (!open_lobby(message) || message.at("lobby").value("playing", true)) return false;
        const auto& members = message.at("lobby").at("members");
        return members.size() == 2 && std::ranges::all_of(members, [](const Json& member) {
            return member.value("ready", false);
        });
    }));
    CHECK(owner.worker.send(control({{"type", "lobby_start"}, {"lobby", lobby.at("id")},
        {"settings_revision", lobby.at("settings_revision")}})));
}

Json start_lobby_match(Session& owner, Session& guest, std::string_view mode, std::string_view level, auto advance) {
    std::cout << "Starting scene test lobby " << mode << " " << level << std::endl;
    const Json settings{{"name", "Scene"}, {"mode", mode}, {"route", "single"}, {"level", level},
                        {"capacity", 2}, {"invite_only", false}};
    await([&] { return owner.client.activity_scope() == 1 && guest.client.activity_scope() == 1; }, advance);
    CHECK(owner.worker.send(control({{"type", "lobby_create"}, {"settings", settings}})));
    const auto lobby = await_menu_message(owner, "lobby_state", advance, open_lobby).at("lobby");
    CHECK(guest.worker.send(control({{"type", "lobby_join"}, {"lobby", lobby.at("id")}})));
    static_cast<void>(await_menu_message(guest, "lobby_state", advance, open_lobby));
    start_existing_lobby(owner, guest, lobby, advance);
    return lobby;
}

void leave_match(Session& session) {
    CHECK(session.worker.send(control({{"type", "free_roam"}})));
}

void cancelled_match_notice_expires_and_clears_on_lobby_return(const std::filesystem::path& executable) {
    Session session;
    session.start(executable, "cancel_notice");
    const auto deliver = [&](const Json& message, double now) {
        CHECK(session.worker.send(control(message)));
        await([&] {
            const auto messages = session.client.take_menu_messages();
            return std::ranges::any_of(messages, [&](const Json& event) {
                return event.value("marker", Json{}) == message.at("type");
            });
        }, [&] { session.client.poll(now); });
    };
    deliver({{"type", "cancel_snapshot"}, {"revision", 1}, {"id", "first"}}, 10.);
    CHECK(session.client.notice() == Notice::match_cancelled);
    deliver({{"type", "cancel_snapshot"}, {"revision", 2}, {"id", "first"}}, 14.);
    CHECK(session.client.notice() == Notice::match_cancelled);
    session.client.poll(15.);
    CHECK(session.client.notice() == Notice::none);
    deliver({{"type", "cancel_snapshot"}, {"revision", 3}, {"id", "first"}}, 16.);
    CHECK(session.client.notice() == Notice::none);

    deliver({{"type", "cancel_snapshot"}, {"revision", 4}, {"id", "second"}}, 20.);
    CHECK(session.client.notice() == Notice::match_cancelled);
    deliver({{"type", "post_match_done"}, {"match", 2}, {"next", "lobby"}}, 21.);
    CHECK(session.client.notice() == Notice::none && session.client.player() == 2);
}

void fill_request_queue(WorkerLink& worker) {
    const auto packet = control({{"type", "queued"}, {"data", std::string(28000, 'x')}});
    unsigned count{};
    for (unsigned attempt = 0; attempt < 3; ++attempt) {
        while (worker.send(packet)) CHECK(++count <= 140);
        std::this_thread::sleep_for(15ms);
    }
    CHECK(count >= 128 && !worker.send(packet) && worker.live());
}

void full_control_backlog_is_consumed_in_order_across_frames(const std::filesystem::path& executable) {
    Session session;
    session.game.api.capabilities |= VMOD_CAP_POPULATION;
    session.game.api.set_population = [](void* context, const vmod_population* population) -> vmod_status {
        if (population) static_cast<GameHost*>(context)->population_updates.push_back(population->levels[0]);
        return VMOD_OK;
    };
    session.start(executable, "bounded");
    std::this_thread::sleep_for(250ms);
    const auto& updates = session.game.population_updates;
    await([&] { return updates.size() == backlog_messages; }, [&] {
        const auto previous = updates.size();
        session.client.poll(1.);
        CHECK(updates.size() - previous <= 16);
    });
    for (unsigned index = 0; index < updates.size(); ++index) CHECK(updates[index] == index + 1);
    CHECK(session.worker.live());
}

void rejected_trick_access_disconnects_before_loading(const std::filesystem::path& executable) {
    Session session;
    session.game.fail_trick_access = true;
    session.start(executable, "stall_load");
    await([&] { return !session.game.logs.empty(); }, [&] { session.tick(1.); });
    CHECK(!session.game.tricks_available && !session.game.loads && !session.game.requests);
    CHECK(!session.client.player() && !session.worker.live());
    CHECK(session.client.status() == "Vector could not enable multiplayer trick access.");
}

void saturated_load_acknowledgement_ends_the_session(const std::filesystem::path& executable) {
    Session session;
    session.start(executable, "stall_load");
    await([&] { return session.game.loads == 1; }, [&] { session.tick(1.); });
    CHECK(session.game.suppressed && session.client.player() == 2);
    fill_request_queue(session.worker);
    CHECK(!session.client.request({{"type", "online_refresh"}}));
    CHECK(session.client.status() == "Could not submit the request. Try again.");
    CHECK(!session.client.request({{"type", "restart_match"}}));
    CHECK(session.client.player() == 2 && session.worker.live());
    session.tick(1.1);
    CHECK(session.client.player() == 0 && !session.worker.live() && !session.game.suppressed);
    CHECK(session.client.status() == "Could not send required room data. Disconnected from the room.");
    await([&] { return session.worker.ready_to_start(); }, [&] { session.client.poll(1.2); });
}

void departure_paths_remain_responsive(const std::filesystem::path& executable) {
    Session session;
    session.start(executable, "stall_attach");
    session.client.poll(1.);
    fill_request_queue(session.worker);
    const auto started = std::chrono::steady_clock::now();
    session.client.cancel_connection();
    const auto cancel_elapsed = std::chrono::steady_clock::now() - started;
    CHECK(cancel_elapsed < 100ms && !session.worker.live());
    std::cout << "stalled attach cancellation_us="
              << std::chrono::duration<double, std::micro>(cancel_elapsed).count() << '\n';
    await([&] { return session.worker.ready_to_start(); }, [&] { session.client.poll(1.1); });

    session.start(executable, "stall_load");
    await([&] { return session.game.loads == 1; }, [&] { session.tick(2.); });
    fill_request_queue(session.worker);
    session.client.leave(2.1);
    CHECK(session.client.status() == "Could not send the leave request. Disconnected locally.");
    CHECK(!session.client.player() && !session.worker.live() && !session.game.suppressed);
    await([&] { return session.worker.ready_to_start(); }, [&] { session.client.poll(2.2); });

    session.start(executable, "stall_load");
    await([&] { return session.game.loads == 2; }, [&] { session.tick(3.); });
    session.client.leave(3.1);
    CHECK(!session.client.player() && session.worker.live() && !session.game.suppressed && !session.game.tricks_available);
    CHECK(session.client.status() == "Leaving room...");
    session.client.poll(5.2);
    CHECK(!session.worker.live() && session.client.status() == "The room did not respond. Disconnected locally.");
}

void reconnect_discards_old_traffic_and_reports_worker_exit(const std::filesystem::path& executable) {
    Session session;
    session.start(executable, "reconnect");
    await([&] { return session.client.roster().size() == 2; }, [&] { session.tick(1.); });
    CHECK(session.client.roster()[1].starts_with("Old host"));
    CHECK(session.worker.send(control({{"type", "test_reconnect"}})));
    await([&] { return session.worker.reconnecting(); }, [] {});
    await([&] {
        const auto roster = session.client.roster();
        return roster.size() == 2 && roster[1].starts_with("New host");
    }, [&] { session.tick(2.); });
    CHECK(session.client.player() == 2 && session.client.room_mode().empty());
    CHECK(!session.game.loads && !session.game.suppressed);

    session.game.frame.generation = 2;
    session.tick(2.1);
    auto previous_frame = session.game.frame;
    previous_frame.generation = 1;
    previous_frame.state = VMOD_SCENE_MENU;
    session.client.tick(previous_frame, 2.2);
    CHECK(session.client.player() == 2 && session.worker.live());

    CHECK(session.worker.send(control({{"type", "test_exit"}})));
    await([&] { return !session.client.player(); }, [&] { session.client.poll(3.); });
    CHECK(session.client.roster().empty() && session.client.status() == "Test worker exited");
    CHECK(session.client.notice() == Notice::online_room_full);
}

void guest_can_leave_during_load_and_rejoin_from_the_same_client(const std::filesystem::path& worker,
                                                                 const std::filesystem::path& server_executable) {
    testing::LocalServer server(server_executable, scene_server_port, worker.parent_path());
    Session host, guest;
    double now{};
    const auto tick = [&] {
        now += .01;
        host.tick(now);
        guest.tick(now);
    };
    host.start(worker, "local", server.address());
    await([&] { return host.client.player() != 0; }, tick);
    guest.start(worker, "local", server.address());
    await([&] { return guest.client.player() != 0 && host.client.roster().size() == 2; }, tick);
    start_lobby_match(host, guest, "team", "DOWNTOWN_STORY_01", tick);
    await([&] { return guest.game.loads == 1; }, tick);
    CHECK(guest.game.suppressed);
    guest.game.frame.state = VMOD_SCENE_LOADING;
    guest.client.leave(now);
    CHECK(!guest.client.player() && !guest.game.suppressed && !guest.game.tricks_available);
    await([&] { return host.client.roster().size() == 1 && guest.worker.ready_to_start(); }, tick);
    CHECK(guest.client.status() == "Disconnected");
    leave_match(host);
    await([&] { return !host.game.suppressed; }, tick);

    ++guest.game.frame.generation;
    guest.game.frame.state = VMOD_SCENE_MENU;
    guest.client.identify("Returning guest", 0);
    guest.start(worker, "local", server.address());
    await([&] { return guest.client.player() != 0 && guest.client.status() == "Connected"; }, tick);
    CHECK(guest.client.activity_scope() == 0 && host.client.roster().size() == 1);
    CHECK(guest.game.loads == 1 && !guest.game.suppressed);
}

void measure_backlog(const std::filesystem::path& executable) {
    for (unsigned sample = 0; sample < 5; ++sample) {
        Session session;
        session.start(executable, "measure");
        std::this_thread::sleep_for(1250ms);
        const auto deadline = std::chrono::steady_clock::now() + 3s;
        std::chrono::steady_clock::duration total{}, longest{};
        unsigned polls{};
        while (session.client.status() != "Backlog complete") {
            const auto start = std::chrono::steady_clock::now();
            CHECK(start < deadline);
            session.client.poll(1.);
            const auto elapsed = std::chrono::steady_clock::now() - start;
            longest = std::max(longest, elapsed);
            total += elapsed;
            ++polls;
            if (session.client.status() != "Backlog complete") std::this_thread::sleep_for(2ms);
        }
        CHECK(polls > 1);
        std::cout << "backlog polls=" << polls << " longest_us="
                  << std::chrono::duration<double, std::micro>(longest).count()
                  << " total_us=" << std::chrono::duration<double, std::micro>(total).count() << '\n';
    }
}

void draws_once_per_frame_across_phase_and_generation_changes(const std::filesystem::path& worker,
                                                              const std::filesystem::path& server_executable) {
    testing::LocalServer server(server_executable, scene_server_port);
    Session host;
    host.start(worker, "local", server.address());
    const auto start = std::chrono::steady_clock::now();
    while (!host.client.player()) {
        const auto now = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        CHECK(now < 5.);
        host.tick(now);
        std::this_thread::sleep_for(2ms);
    }
    host.client.enable_before_draw();
    auto& frame = host.game.frame;
    const auto initial_draws = host.game.draws;
    ++frame.sequence;
    host.client.before_draw(frame.generation + 1, frame.seconds);
    host.client.tick(frame, frame.seconds);
    CHECK(host.game.draws == initial_draws + 1);
    ++frame.sequence;
    host.client.before_draw(frame.generation, frame.seconds);
    CHECK(host.game.draws == initial_draws + 2);
    host.client.before_draw(frame.generation, frame.seconds);
    host.client.tick(frame, frame.seconds);
    CHECK(host.game.draws == initial_draws + 2);
    ++frame.generation;
    host.client.before_draw(frame.generation, frame.seconds);
    host.client.tick(frame, frame.seconds);
    CHECK(host.game.draws == initial_draws + 3);
    frame.design[0] = 1000;
    frame.design[1] = 600;
    const auto searching_visible = [&] {
        return std::ranges::any_of(host.game.labels, [](const auto& label) {
            return label.find("Finding a match") != std::string::npos;
        });
    };
    ++frame.sequence;
    host.client.tick(frame, frame.seconds, {}, "team");
    CHECK(searching_visible());
    ++frame.sequence;
    host.client.before_draw(frame.generation, frame.seconds);
    CHECK(searching_visible());
    host.client.tick(frame, frame.seconds);
    ++frame.sequence;
    host.client.before_draw(frame.generation, frame.seconds);
    CHECK(!searching_visible());
    std::string offered_mode = "team";
    MatchPrompt offer{"queued-offer", offered_mode, 5., false, false};
    ++frame.sequence;
    host.client.tick(frame, frame.seconds, offer);
    offered_mode.assign("xxxx");
    offer.mode = "hunter";
    ++frame.sequence;
    host.client.before_draw(frame.generation, frame.seconds);
    CHECK(std::ranges::any_of(host.game.labels, [](const auto& label) {
        return label.find("Match found") != std::string::npos && label.find("Team") != std::string::npos;
    }));
}

void real_room_messages_apply_tutorial_policy(const std::filesystem::path& worker,
                                            const std::filesystem::path& server_executable, std::string_view mode,
                                            std::string_view level) {
    testing::LocalServer server(server_executable, scene_server_port, worker.parent_path());
    Session host(level), guest(level);
    const auto start = std::chrono::steady_clock::now();
    const auto until = [&](std::string_view step, auto ready) {
        const auto deadline = std::chrono::steady_clock::now() + 5s;
        while (!ready()) {
            if (std::chrono::steady_clock::now() >= deadline) {
                throw std::runtime_error(std::string(mode) + " on " + std::string(level) + ": timed out during " + std::string(step)
                    + "; host: " + std::string(host.client.status()) + "; guest: " + std::string(guest.client.status()));
            }
            const auto now = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
            host.tick(now);
            guest.tick(now);
            std::this_thread::sleep_for(2ms);
        }
    };
    const auto advance = [&] {
        const auto now = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        host.tick(now);
        guest.tick(now);
    };
    host.start(worker, "local", server.address());
    until("host connection", [&] { return host.client.player() != 0; });
    guest.start(worker, "local", server.address());
    until("guest connection", [&] { return guest.client.player() != 0 && host.client.roster().size() == 2
        && guest.client.roster().size() == 2; });
    CHECK(!host.game.suppressed && !guest.game.suppressed);
    CHECK(host.game.tricks_available && guest.game.tricks_available);
    const auto lobby = start_lobby_match(host, guest, mode, level, advance);
    until("competitive load", [&] { return host.game.loads && guest.game.loads; });
    CHECK(host.game.suppressed && guest.game.suppressed);
    CHECK(host.game.tricks_available && guest.game.tricks_available);
    leave_match(host);
    leave_match(guest);
    until("free roam", [&] { return !host.game.suppressed && !guest.game.suppressed; });
    start_existing_lobby(host, guest, lobby, advance, true);
    until("second match", [&] { return host.game.suppressed && guest.game.suppressed; });
    guest.game.fail_release = true;
    guest.worker.stop();
    guest.client.poll(1.);
    CHECK(guest.game.suppressed && guest.client.player() == 0);
    const auto requests_after_departure = guest.game.tutorial_requests;
    CHECK(guest.game.logs.size() == 1);
    guest.game.fail_release = false;
    guest.client.poll(1.1);
    CHECK(guest.game.suppressed && guest.game.tutorial_requests == requests_after_departure);
    guest.client.poll(1.3);
    CHECK(!guest.game.suppressed);
    host.game.frame.state = VMOD_SCENE_MENU;
    host.tick(2.);
    CHECK(!host.game.suppressed);
}

void rejected_tutorial_policy_leaves_the_room_without_loading(const std::filesystem::path& worker,
                                                            const std::filesystem::path& server_executable) {
    testing::LocalServer server(server_executable, scene_server_port);
    Session host, guest;
    host.game.fail_enable = true;
    const auto start = std::chrono::steady_clock::now();
    const auto advance = [&] {
        const auto now = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        host.tick(now);
        guest.tick(now);
    };
    const auto until = [&](auto ready) {
        const auto deadline = std::chrono::steady_clock::now() + 5s;
        while (!ready()) {
            CHECK(std::chrono::steady_clock::now() < deadline);
            advance();
            std::this_thread::sleep_for(2ms);
        }
    };
    host.start(worker, "local", server.address());
    until([&] { return host.client.player() != 0; });
    guest.start(worker, "local", server.address());
    until([&] { return guest.client.player() != 0; });
    start_lobby_match(host, guest, "one_life", "DOWNTOWN_STORY_01", advance);
    until([&] { return !host.client.player() && !host.worker.live(); });
    CHECK(!host.game.loads && !host.game.requests && !host.game.suppressed);
    CHECK(host.game.tutorial_requests == 1 && host.game.logs.size() == 1);
    CHECK(host.client.status().find("tutorial policy") != std::string_view::npos);
    const auto failure = std::string(host.client.status());
    host.client.poll(10.);
    CHECK(host.client.status() == failure);
    CHECK(host.game.tutorial_requests == 1);
    host.client.reset();
    CHECK(host.client.status().empty());
}

void real_hunter_shot_reaches_both_sdk_observers_and_expires(const std::filesystem::path& worker,
                                                            const std::filesystem::path& server_executable) {
    testing::LocalServer server(server_executable, scene_server_port + 1, worker.parent_path());
    Session host, guest;
    host.game.prepare_hunter(0, 1);
    guest.game.prepare_hunter(800, -1);
    for (auto* game : {&host.game, &guest.game}) {
        game->frame.transform[4] = 100.f;
        game->frame.transform[5] = -300.f;
        game->api.draw_scene = [](void* context, const vmod_scene_draw* draw) -> vmod_status {
            auto& game = *static_cast<GameHost*>(context);
            if (!draw || game.saw_cooldown) return VMOD_OK;
            const auto scale = hud_scale(game.frame.design[0], game.frame.design[1]);
            unsigned rim = 0;
            for (const auto& polygon : std::span(draw->polygons, draw->polygon_count)) {
                if (polygon.count != 4 || polygon.rgba[3] <= 0.f) continue;
                const auto* p = draw->points + polygon.first;
                const auto thickness = std::hypot(p[1].x - p[0].x, p[1].y - p[0].y);
                if (std::abs(thickness - HunterCooldown::stroke * scale) < .001f) ++rim;
            }
            game.saw_cooldown = rim >= HunterCooldown::segments && rim <= HunterCooldown::segments + 1;
            return VMOD_OK;
        };
    }
    const auto start = std::chrono::steady_clock::now();
    double now = 0;
    const auto until = [&](std::string_view step, auto ready) {
        const auto deadline = std::chrono::steady_clock::now() + 8s;
        while (!ready()) {
            if (std::chrono::steady_clock::now() >= deadline) {
                throw std::runtime_error("Hunter effects timed out during " + std::string(step)
                    + "; host: " + std::string(host.client.status()) + "; guest: " + std::string(guest.client.status())
                    + "; loads " + std::to_string(host.game.loads) + "/" + std::to_string(guest.game.loads)
                    + "; requests " + std::to_string(host.game.requests) + "/" + std::to_string(guest.game.requests)
                    + "; charge sounds " + std::to_string(host.game.charge_sounds) + "/" + std::to_string(guest.game.charge_sounds)
                    + "; active effects " + std::to_string(host.game.effects.size()) + "/" + std::to_string(guest.game.effects.size()));
            }
            now = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
            host.tick(now);
            guest.tick(now);
            std::this_thread::sleep_for(2ms);
        }
    };
    host.start(worker, "local", server.address());
    until("host connection", [&] { return host.client.player() != 0; });
    guest.start(worker, "local", server.address());
    until("roster", [&] { return guest.client.player() != 0 && host.client.roster().size() == 2
        && guest.client.roster().size() == 2; });
    start_lobby_match(host, guest, "hunter", "DOWNTOWN_STORY_01", [&] {
        now = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        host.tick(now);
        guest.tick(now);
    });
    const auto release_ready = now + 5.;
    until("released combat telemetry", [&] { return now >= release_ready; });
    CHECK(!host.game.saw_cooldown && !guest.game.saw_cooldown);
    host.game.shoot = guest.game.shoot = true;
    until("shot charge on both observers", [&] { return host.game.charge_sounds && guest.game.charge_sounds; });
    CHECK(host.game.charge_sounds == 1 && guest.game.charge_sounds == 1);
    until("confirmed impact on both observers", [&] { return host.game.hit_sounds && guest.game.hit_sounds; });
    CHECK(host.game.hit_sounds == 1 && guest.game.hit_sounds == 1);
    const auto impact_observed = now;
    until("body expiry", [&] { return now >= impact_observed + 1.05; });
    CHECK(host.game.effects.empty() && guest.game.effects.empty());
    CHECK(host.game.saw_cooldown && guest.game.saw_cooldown);
    CHECK(host.game.charge_sounds == 1 && guest.game.charge_sounds == 1);
    CHECK(host.game.hit_sounds == 1 && guest.game.hit_sounds == 1);
    const auto releases = host.game.effect_releases;
    host.game.effect_failure = true;
    until("SDK failure cleanup", [&] { return host.game.effect_releases > releases; });
    CHECK(host.game.effects.empty());
    host.game.effect_failure = false;
    host.client.reset();
    guest.client.reset();
    CHECK(guest.game.effect_releases > 0);
}

void physical_runner_crouch_is_replicated_to_the_other_client(const std::filesystem::path& worker,
                                                            const std::filesystem::path& server_executable) {
    testing::LocalServer server(server_executable, 39368, worker.parent_path());
    Session host, guest;
    const auto motion = worker.parent_path().parent_path() / "motion";
    for (auto* session : {&host, &guest}) {
        session->game.prepare_hunter(session == &host ? 0.f : 800.f, 1);
        auto& api = session->game.api;
        api.capabilities |= VMOD_CAP_LOCAL_POSE | VMOD_CAP_NATIVE_ACTORS;
        api.sample_input = [](void* context, const vmod_input_request* request, vmod_input_sample* input) -> vmod_status {
            *input = {};
            input->focused = 1;
            input->focus_generation = 1;
            const auto& game = *static_cast<GameHost*>(context);
            input->keyboard['E' / 32] = game.crouch_key ? request->keyboard['E' / 32] & (1u << ('E' % 32)) : 0;
            return VMOD_OK;
        };
        api.routed_input = [](void*, uint32_t* mode, uint32_t* actions) -> vmod_status {
            *mode = VMOD_INPUT_ALIASES;
            *actions = 0;
            return VMOD_OK;
        };
        api.set_local_pose = [](void* context, const vmod_local_pose* pose) -> vmod_status {
            auto& game = *static_cast<GameHost*>(context);
            game.local_head.reset();
            if (pose) {
                CHECK(pose->sequence == game.frame.sequence && pose->generation == game.frame.generation);
                CHECK(pose->point_count == game.mesh.point_count);
                for (auto joint = 0u; joint < pose->point_count; ++joint) {
                    if (std::string_view(game.mesh.names[joint]) == "NHead") game.local_head = pose->points[joint][1];
                }
            }
            return VMOD_OK;
        };
        api.draw_remote_actors = [](void* context, uint64_t, const vmod_remote_actor* actors, uint32_t count) -> vmod_status {
            auto& game = *static_cast<GameHost*>(context);
            game.remote_heads.clear();
            for (auto index = 0u; index < count; ++index) {
                const auto& actor = actors[index];
                for (auto joint = 0u; joint < actor.point_count; ++joint) {
                    if (std::string_view(actor.names[joint]) == "NHead")
                        game.remote_heads[static_cast<PlayerId>(actor.player)] = actor.points[joint][1];
                }
            }
            return VMOD_OK;
        };
        std::fill(std::begin(session->game.frame.animation), std::end(session->game.frame.animation), '\0');
        std::ranges::copy(std::string_view("RunForward"), session->game.frame.animation);
        session->client.set_motion(motion / "catalog.json", motion / "clips.bin");
    }
    const auto started = std::chrono::steady_clock::now();
    double now = 0.;
    const auto advance = [&] {
        now = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
        for (auto* session : {&host, &guest}) {
            session->game.frame.elapsed_ticks = static_cast<uint32_t>(now * 60);
            session->client.motion_ready();
            session->tick(now);
        }
    };
    host.start(worker, "local", server.address());
    await([&] { return host.client.player() != 0; }, advance);
    guest.start(worker, "local", server.address());
    await([&] { return guest.client.player() && host.client.roster().size() == 2; }, advance);
    start_lobby_match(host, guest, "hunter", "DOWNTOWN_STORY_01", advance);
    await([&] { return host.client.debug_state(std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count()).value("running", false) && guest.client.debug_state(std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count()).value("running", false); }, advance);
    auto& runner = host.client.debug_state(std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count()).value("role", "") == "runner" ? host : guest;
    auto& observer = &runner == &host ? guest : host;
    const auto runner_id = runner.client.player();
    await([&] { return observer.game.remote_heads.contains(runner_id); }, advance);
    const auto upright_head = observer.game.remote_heads.at(runner_id);
    runner.game.crouch_key = true;
    await([&] { return runner.game.local_head && *runner.game.local_head > upright_head + 20.f; }, advance);
    await([&] { return observer.game.remote_heads.contains(runner_id)
        && observer.game.remote_heads.at(runner_id) > upright_head + 20.f; }, advance);
    CHECK(!observer.game.local_head);
    runner.game.crouch_key = false;
    await([&] { return !runner.game.local_head; }, advance);
    await([&] { return observer.game.remote_heads.contains(runner_id)
        && std::abs(observer.game.remote_heads.at(runner_id) - upright_head) < 1.f; }, advance);
}

}

int main(int argc, char** argv) {
    if (argc != 2 && argc != 3) return 2;
    try {
        if (std::string_view(argv[1]) == "bridge") return scripted_worker();
        if (std::string_view(argv[1]) == "--measure-backlog") {
            measure_backlog(std::filesystem::canonical(argv[0]));
            return 0;
        }
        if (argc != 3) return 2;
        const auto worker = std::filesystem::canonical(argv[1]);
        const auto server = std::filesystem::canonical(argv[2]);
        const auto self = std::filesystem::canonical(argv[0]);
        delayed_pongs_do_not_shift_the_round_clock();
        free_roam_pause_marker_does_not_require_names(self);
        queued_poses_keep_their_arrival_time(self);
        infection_speed_markers(self);
        nearby_opacity_tracks_pursuer_roles(self);
        population_and_round_revisions_restart_with_each_activity(self);
        cancelled_match_notice_expires_and_clears_on_lobby_return(self);
        remote_models_follow_round_presentation(self);
        full_control_backlog_is_consumed_in_order_across_frames(self);
        rejected_trick_access_disconnects_before_loading(self);
        saturated_load_acknowledgement_ends_the_session(self);
        departure_paths_remain_responsive(self);
        reconnect_discards_old_traffic_and_reports_worker_exit(self);
        for (const auto resource : {"hunter_geometry.json", "hunter_immunity.json"}) {
            if (!std::filesystem::is_regular_file(worker.parent_path() / resource)) {
                throw std::runtime_error("Stage the packaged Hunter resources beside the integration-test worker: "
                    + std::string(resource));
            }
        }
        infection_pulses_keep_their_lifetime_across_clock_corrections();
        draws_once_per_frame_across_phase_and_generation_changes(worker, server);
        for (const auto mode : {"one_life", "team", "hunter"}) {
            for (const auto level : {"DOWNTOWN_STORY_01", "CONSTRUCTION_STORY_01", "TECHPARK_STORY_01"}) {
                real_room_messages_apply_tutorial_policy(worker, server, mode, level);
            }
        }
        menu_return_preserves_the_worker_and_player_identity(worker, server);
        rejected_tutorial_policy_leaves_the_room_without_loading(worker, server);
        real_hunter_shot_reaches_both_sdk_observers_and_expires(worker, server);
        physical_runner_crouch_is_replicated_to_the_other_client(worker, server);
        guest_can_leave_during_load_and_rejoin_from_the_same_client(worker, server);
        std::cout << "Scene lifecycle and competitive tutorial policy passed with real workers and a local server\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}