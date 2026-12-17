#include "local_server.hpp"
#include "protocol/activity_wire.hpp"
#include "presentation/motion.hpp"
#include "network/worker_link.hpp"
#include "network/remembered_login.hpp"
#include "network/login_lock.hpp"
#include "room.hpp"
#include "../test.hpp"

#include <algorithm>
#include <chrono>

using namespace multiplayer;
using namespace std::chrono_literals;

namespace {

int pose_backlog_worker(HANDLE input, HANDLE output, const Json& settings) {
    std::optional<MotionCatalog> motion;
    if (const auto path = settings.find("motion"); path != settings.end()) {
        const auto root = std::filesystem::path(path->get<std::string>());
        motion.emplace(root / "catalog.json", root / "clips.bin");
    }
    Pose pose;
    pose.epoch = 1;
    pose.vertices = {{0., 0.}, {10., -50.}};
    pose.depths = {0.f, 0.f};
    const Json mesh{{"node_names", {"NPivot", "NHead"}}};
    for (unsigned sequence = 1; sequence <= 90; ++sequence) {
        pose.sequence = sequence;
        pose.stamp = sequence / 30.;
        for (PlayerId player = 2; player <= 4; ++player) {
            pose.player = player;
            const auto encoded = motion && sequence % 2 == 0
                ? motion->compress(pose, mesh, "AboveCarStart", 8, 2, 4, 1) : encode_pose(pose);
            CHECK(encoded);
            CHECK(sequence % 2 != 0 || !motion || decode_motion(*encoded));
            CHECK(write_packet(output, *activity_datagram(7, *encoded)));
        }
    }
    pose.sequence = 88;
    pose.stamp = 88. / 30;
    for (PlayerId player = 2; player <= 4; ++player) {
        pose.player = player;
        CHECK(write_packet(output, *activity_datagram(7, *encode_pose(pose))));
    }
    CHECK(write_packet(output, control({{"type", "backlog_ready"}})));
    PipeReader reader;
    while (!reader.closed()) {
        reader.next(input);
        std::this_thread::sleep_for(2ms);
    }
    return 0;
}

void incoming_pose_backlog_retains_recent_history(const std::filesystem::path& executable, bool measure = false,
                                                 const std::filesystem::path& motion = {}) {
    WorkerLink link;
    Json settings{{"type", "attach"}, {"role", "pose_backlog"}};
    if (!motion.empty()) settings["motion"] = motion.string();
    link.start(executable, control(settings));
    const auto queued_deadline = std::chrono::steady_clock::now() + 3s;
    while (!link.queue_diagnostics().controls) {
        CHECK(link.live() && std::chrono::steady_clock::now() < queued_deadline);
        std::this_thread::sleep_for(2ms);
    }
    std::this_thread::sleep_for(100ms);
    const auto queue = link.queue_diagnostics();
    CHECK(queue.controls == 1 && queue.poses == 6);
    CHECK(queue.coalesced == 264 && queue.reordered == 3 && !queue.dropped);
    bool ready = false;
    std::map<PlayerId, std::vector<unsigned>> sequences;
    const auto deadline = std::chrono::steady_clock::now() + 3s;
    while (!ready && std::chrono::steady_clock::now() < deadline) {
        if (const auto bytes = link.next_message()) {
            if (const auto message = read_control(*bytes)) ready = message->value("type", "") == "backlog_ready";
            else if (const auto packet = read_activity_datagram(*bytes)) {
                const auto pose = decode_pose(packet->payload);
                CHECK(pose);
                sequences[pose->player].push_back(pose->sequence);
            }
        } else std::this_thread::sleep_for(2ms);
    }
    CHECK(ready);
    double residence{};
    while (const auto bytes = link.next_message(&residence)) {
        CHECK(residence >= .08);
        const auto packet = read_activity_datagram(*bytes);
        CHECK(packet);
        if (const auto compressed = decode_motion(packet->payload)) {
            CHECK(!motion.empty());
            sequences[compressed->player].push_back(compressed->sequence);
        } else {
            const auto pose = decode_pose(packet->payload);
            CHECK(pose);
            sequences[pose->player].push_back(pose->sequence);
        }
    }
    if (measure) {
        Json result{{"coalesced", queue.coalesced}, {"reordered", queue.reordered},
            {"dropped", queue.dropped}, {"poses", queue.poses},
            {"maximum_residence_ms", link.queue_diagnostics().maximum_residence_seconds * 1000},
            {"sequences", Json::object()}};
        for (const auto& [player, samples] : sequences) result["sequences"][std::to_string(player)] = samples;
        std::cout << result.dump() << '\n';
        return;
    }
    CHECK(sequences.size() == 3);
    for (const auto& [player, samples] : sequences) CHECK(samples == std::vector<unsigned>{89, 90});
}

std::string attach(std::string_view role, std::string_view address = {}) {
    return control({{"type", "attach"}, {"role", role}, {"address", address}, {"name", "Bridge test"}});
}

int pose_fairness_worker(PipeReader& reader, HANDLE input, HANDLE output) {
    Pose pose;
    pose.epoch = 1;
    pose.vertices = {{0., 0.}, {10., -50.}};
    pose.depths = {0.f, 0.f};
    for (unsigned cycle = 1; cycle <= 90; ++cycle) {
        pose.sequence = cycle;
        pose.stamp = cycle / 20.;
        for (PlayerId player = 2; player <= 4; ++player) {
            pose.player = player;
            CHECK(write_packet(output, *activity_datagram(7, *encode_pose(pose))));
        }
        CHECK(write_packet(output, control({{"type", "pose_cycle_ready"}, {"cycle", cycle}})));
        bool advanced = false;
        while (!advanced && !reader.closed()) {
            if (const auto bytes = reader.next(input)) {
                const auto message = read_control(*bytes);
                CHECK(message && message->value("type", "") == "advance_pose_cycle" && message->at("cycle") == cycle);
                advanced = true;
            } else std::this_thread::sleep_for(2ms);
        }
        CHECK(advanced);
    }
    while (!reader.closed()) {
        reader.next(input);
        std::this_thread::sleep_for(2ms);
    }
    return 0;
}

void continuously_updated_pose_streams_do_not_starve_a_budgeted_reader(const std::filesystem::path& executable) {
    WorkerLink link;
    link.start(executable, attach("pose_fairness"));
    std::map<PlayerId, unsigned> delivered;
    for (unsigned cycle = 1; cycle <= 90; ++cycle) {
        const auto deadline = std::chrono::steady_clock::now() + 3s;
        while (!link.queue_diagnostics().controls) {
            CHECK(link.live() && std::chrono::steady_clock::now() < deadline);
            std::this_thread::sleep_for(2ms);
        }
        const auto marker = link.next_message();
        CHECK(marker);
        const auto message = read_control(*marker);
        CHECK(message && message->value("type", "") == "pose_cycle_ready" && message->at("cycle") == cycle);
        const auto bytes = link.next_message();
        CHECK(bytes);
        const auto packet = read_activity_datagram(*bytes);
        CHECK(packet);
        const auto pose = decode_pose(packet->payload);
        CHECK(pose && pose->sequence >= cycle - 1);
        ++delivered[pose->player];
        CHECK(link.send(control({{"type", "advance_pose_cycle"}, {"cycle", cycle}})));
    }
    std::cout << "Budgeted pose delivery: " << Json(delivered).dump() << '\n';
    for (PlayerId player = 2; player <= 4; ++player) CHECK(delivered[player] >= 20);
    CHECK(!link.queue_diagnostics().dropped);
}

Json wait(WorkerLink& link, std::string_view kind, std::string_view phase = {}, std::chrono::seconds timeout = 5s) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline) {
        while (const auto bytes = link.next_message()) {
            if (const auto data = read_control(*bytes); data && data->value("type", Json{}) == Json(kind)
                && (phase.empty() || (data->at("state").value("phase", Json{}) == Json(phase)))) return *data;
        }
        if (!link.live()) break;
        std::this_thread::sleep_for(2ms);
    }
    const auto failure = link.take_failure();
    throw std::runtime_error(failure ? failure->diagnostic : "Worker did not send " + std::string(kind));
}

int run_exit_client(const std::filesystem::path& worker, const char* address) {
    CHECK(SetEnvironmentVariableW(L"VECTOR_PLATFORM_CHILD_GRACE", L"1"));
    WorkerLink link;
    link.start(worker, attach("local", address), true);
    wait(link, "welcome");
    Sleep(15000);
    return 1;
}

void game_exit_releases_server_slot(const std::filesystem::path& self, const std::filesystem::path& worker,
                                    const testing::LocalServer& server) {
    Handle job(CreateJobObjectW(nullptr, nullptr));
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    CHECK(job && SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation, &limits, sizeof(limits)));
    const auto address = server.address();
    auto command = L"\"" + self.wstring() + L"\" --exit-client \"" + worker.wstring() + L"\" "
        + std::wstring(address.begin(), address.end());
    STARTUPINFOW startup{sizeof(startup)};
    PROCESS_INFORMATION process{};
    CHECK(CreateProcessW(self.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_SUSPENDED | CREATE_NO_WINDOW,
                         nullptr, nullptr, &startup, &process));
    Handle game(process.hProcess), thread(process.hThread);
    if (!AssignProcessToJobObject(job.get(), game.get())) {
        TerminateProcess(game.get(), 1);
        throw std::runtime_error("Could not guard exit test client");
    }
    CHECK(ResumeThread(thread.get()) != DWORD(-1));
    CHECK(server.wait_for_players(1, 6s));
    CHECK(TerminateProcess(game.get(), 0));
    CHECK(WaitForSingleObject(game.get(), 2000) == WAIT_OBJECT_0);
    const auto started = std::chrono::steady_clock::now();
    JOBOBJECT_BASIC_ACCOUNTING_INFORMATION status{};
    do {
        CHECK(QueryInformationJobObject(job.get(), JobObjectBasicAccountingInformation, &status, sizeof(status), nullptr));
        if (!status.ActiveProcesses) break;
        std::this_thread::sleep_for(5ms);
    } while (std::chrono::steady_clock::now() - started < 750ms);
    CHECK(!status.ActiveProcesses);
    CHECK(server.wait_for_players(0, 3s));
    std::cout << "Server reported a free slot after game exit in "
              << std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count()
              << " ms\n";
}

void credential_contention(const std::filesystem::path& executable) {
    const auto origin = "https://lock-" + std::to_string(GetCurrentProcessId()) + ".invalid";
    const std::string original(64, 'a'), replacement(64, 'b');
    save_login(origin, original);
    Handle writer;
    {
        LoginLock compare(origin);
        CHECK(read_login(origin) == original);
        auto command = L"\"" + executable.wstring() + L"\" --save-test-key " + std::to_wstring(GetCurrentProcessId());
        STARTUPINFOW startup{sizeof(startup)};
        PROCESS_INFORMATION process{};
        CHECK(CreateProcessW(executable.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                             nullptr, nullptr, &startup, &process));
        writer.reset(process.hProcess);
        Handle thread(process.hThread);
        CHECK(WaitForSingleObject(writer.get(), 150) == WAIT_TIMEOUT);
        erase_login(origin, original);
    }
    CHECK(WaitForSingleObject(writer.get(), 5000) == WAIT_OBJECT_0);
    erase_login(origin, original);
    CHECK(read_login(origin) == replacement);
    erase_login(origin, replacement);
    {
        LoginLock blocked(origin);
        WorkerLink link;
        link.start(executable, attach("remember"), true, origin);
        std::this_thread::sleep_for(250ms);
        const auto start = std::chrono::steady_clock::now();
        link.stop();
        const auto elapsed = std::chrono::steady_clock::now() - start;
        std::cout << "Blocked credential stop in " << std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count() << " ms\n";
        CHECK(elapsed < 1200ms);
    }
    const auto until = std::chrono::steady_clock::now() + 2s;
    while (read_login(origin).empty() && std::chrono::steady_clock::now() < until)
        std::this_thread::sleep_for(10ms);
    CHECK(read_login(origin) == original);
    erase_login(origin, original);
}

void remembered_login_survives_worker_shutdown(const std::filesystem::path& executable) {
    const auto origin = "https://login-" + std::to_string(GetCurrentProcessId()) + ".invalid";
    const std::string token(64, 'a');
    CHECK(read_login(origin).empty());
    {
        WorkerLink link;
        link.start(executable, attach("remember"), true, origin);
        CHECK(!wait(link, "bridge_discord").contains("remembered"));
        CHECK(read_login(origin) == token);
    }
    CHECK(read_login(origin) == token && read_login(origin + ":444").empty());
    erase_login(origin, std::string(64, 'b'));
    CHECK(read_login(origin) == token);
    for (const bool sign_out : {false, true}) {
        WorkerLink link;
        link.start(executable, attach("remember"), true, origin, read_login(origin));
        CHECK(!wait(link, "bridge_discord").contains("remembered"));
        CHECK(link.disconnect(sign_out));
        const auto deadline = std::chrono::steady_clock::now() + 3s;
        while (link.live() && std::chrono::steady_clock::now() < deadline) std::this_thread::sleep_for(5ms);
        CHECK(!link.live() && read_login(origin).empty() == sign_out);
    }
    save_login(origin, token);
    WorkerLink revoked;
    revoked.start(executable, attach("revoked"), true, origin, token);
    const auto deadline = std::chrono::steady_clock::now() + 3s;
    while (revoked.live() && std::chrono::steady_clock::now() < deadline) std::this_thread::sleep_for(5ms);
    CHECK(!revoked.live() && read_login(origin).empty());
}

int check_queue_worker(PipeReader& reader, HANDLE input, HANDLE output) {
    std::this_thread::sleep_for(350ms);
    auto order = Json::array();
    while (!reader.closed()) {
        if (const auto bytes = reader.next(input)) {
            if (const auto data = read_control(*bytes)) {
                if (data->value("type", Json{}) == "record") order.push_back(data->at("token"));
            } else {
                order.push_back(*bytes);
                if (*bytes == "Latest pose") break;
            }
        } else {
            std::this_thread::sleep_for(2ms);
        }
    }
    CHECK(!reader.closed());
    for (unsigned index = 0; index < 128; ++index) CHECK(write_packet(output, "Incoming pose"));
    CHECK(write_packet(output, control({{"type", "queue_result"}, {"order", order}})));
    while (!reader.closed()) {
        reader.next(input);
        std::this_thread::sleep_for(2ms);
    }
    return 0;
}

void reliable_fifo_with_pose_coalescing_and_inbound_priority(const std::filesystem::path& executable) {
    WorkerLink link;
    link.start(executable, attach("queue_contract"));
    const auto record = [](unsigned token) { return control({{"type", "record"}, {"token", token}}); };
    CHECK(!link.send_batch(std::vector<std::string>(129, record(99))));
    const auto padding = control({{"type", "padding"}, {"data", std::string(28000, 'x')}});
    for (unsigned index = 0; index < 8; ++index) CHECK(link.send(padding));
    CHECK(link.send_batch({record(1), record(2)}));
    link.pose("Replaced pose");
    link.pose("Latest pose");
    std::this_thread::sleep_for(650ms);
    const auto first = link.next_message();
    CHECK(first);
    const auto result = read_control(*first);
    CHECK(result && result->value("type", Json{}) == "queue_result");
    CHECK(result->at("order") == Json::array({1, 2, "Latest pose"}));
    CHECK(link.next_message() == "Incoming pose");
}

void repeated_disconnect_preserves_the_last_queue_slot(const std::filesystem::path& executable) {
    WorkerLink link;
    link.start(executable, attach("blocked_reader"));
    wait(link, "reader_ready");
    const std::string padding(bridge_packet_limit, 'x');
    CHECK(link.send_batch(std::vector<std::string>(4, padding)));
    const auto deadline = std::chrono::steady_clock::now() + 5s;
    while (link.queue_diagnostics().outgoing > 2 && std::chrono::steady_clock::now() < deadline)
        std::this_thread::sleep_for(2ms);
    const auto queued = link.queue_diagnostics().outgoing;
    CHECK(queued > 0 && queued <= 2);
    CHECK(link.send_batch(std::vector<std::string>(127 - queued, "data")));
    CHECK(link.disconnect());
    CHECK(link.queue_diagnostics().outgoing == 128);
    CHECK(link.disconnect());
    CHECK(!link.send("data"));
    CHECK(link.queue_diagnostics().outgoing == 128);
}

std::vector<std::string> activity_stream_sequence() {
    return {control({{"type", "simulation_repair"}, {"generation", 1}}),
        *activity_stream(7, "VAC1 first checkpoint part"), *activity_stream(7, "VAD1 ordered directive"),
        control({{"type", "simulation_repair"}, {"generation", 2}}),
        *activity_stream(7, "VAC1 second checkpoint part"), control({{"type", "stream_complete"}})};
}

int activity_stream_worker(PipeReader& reader, HANDLE input, HANDLE output) {
    CHECK(write_packet(output, *activity_datagram(7, "Queued unreliable pose")));
    for (const auto& packet : activity_stream_sequence()) CHECK(write_packet(output, packet));
    while (!reader.closed()) {
        reader.next(input);
        std::this_thread::sleep_for(2ms);
    }
    return 0;
}

void reliable_activity_streams_preserve_order_with_json_controls(const std::filesystem::path& executable) {
    WorkerLink link;
    link.start(executable, attach("activity_stream"));
    const auto packets = activity_stream_sequence();
    const auto deadline = std::chrono::steady_clock::now() + 3s;
    WorkerQueueDiagnostics queued;
    do {
        CHECK(link.live() && std::chrono::steady_clock::now() < deadline);
        std::this_thread::sleep_for(2ms);
        queued = link.queue_diagnostics();
    } while (queued.controls + queued.poses != packets.size() + 1);
    CHECK(queued.controls == packets.size() && queued.poses == 1 && !queued.dropped);
    for (const auto& packet : packets) CHECK(link.next_message() == packet);
    CHECK(link.next_message() == activity_datagram(7, "Queued unreliable pose"));
    CHECK(!link.next_message());
}

}

int main(int argc, char** argv) {
    try {
        if (argc == 3 && std::string_view(argv[1]) == "--save-test-key") {
            save_login("https://lock-" + std::to_string(std::stoul(argv[2])) + ".invalid", std::string(64, 'b'));
            return 0;
        }
        if (argc == 4 && std::string_view(argv[1]) == "--exit-client") return run_exit_client(argv[2], argv[3]);
        if (argc != 2 && argc != 3) return 2;
        if (std::string_view(argv[1]) == "--measure-pose-backlog") {
            incoming_pose_backlog_retains_recent_history(std::filesystem::canonical(argv[0]), true);
            return 0;
        }
        if (std::string_view(argv[1]) == "bridge") {
            PipeReader reader;
            const auto input = GetStdHandle(STD_INPUT_HANDLE);
            const auto output = GetStdHandle(STD_OUTPUT_HANDLE);
            while (!reader.closed()) {
                if (const auto packet = reader.next(input)) {
                    const auto command = read_control(*packet);
                    CHECK(command);
                    if (command->value("role", Json{}) == "revoked") {
                        CHECK(write_packet(output, control({{"type", "bridge_discord"}, {"revoked", true}})));
                        return 0;
                    }
                    if (command->value("role", Json{}) == "remember") {
                        CHECK(write_packet(output, control({{"type", "bridge_discord"}, {"url", ""},
                            {"remembered", std::string(64, 'a')}})));
                        while (!reader.closed()) {
                            if (reader.next(input)) return 0;
                            std::this_thread::sleep_for(2ms);
                        }
                        return 0;
                    }
                    if (command->value("role", Json{}) == "pose_backlog") return pose_backlog_worker(input, output, *command);
                    if (command->value("role", Json{}) == "pose_fairness") return pose_fairness_worker(reader, input, output);
                    if (command->value("role", Json{}) == "blocked_reader") {
                        CHECK(write_packet(output, control({{"type", "reader_ready"}})));
                        std::this_thread::sleep_for(10s);
                        return 1;
                    }
                    if (command->value("role", Json{}) == "queue_contract") return check_queue_worker(reader, input, output);
                    if (command->value("role", Json{}) == "activity_stream") return activity_stream_worker(reader, input, output);
                    std::this_thread::sleep_for(50ms);
                    CHECK(write_packet(output, control({{"type", "bridge_status"},
                        {"text", "Precise terminal admission failure"}, {"terminal", true}})));
                    CloseHandle(input);
                    return 0;
                }
                std::this_thread::sleep_for(2ms);
            }
            return 1;
        }
        const auto self = std::filesystem::canonical(argv[0]);
        credential_contention(self);
        remembered_login_survives_worker_shutdown(self);
        incoming_pose_backlog_retains_recent_history(self);
        continuously_updated_pose_streams_do_not_starve_a_budgeted_reader(self);
        if (argc == 3) incoming_pose_backlog_retains_recent_history(self, false,
            std::filesystem::canonical(argv[1]).parent_path().parent_path() / "motion");
        reliable_fifo_with_pose_coalescing_and_inbound_priority(self);
        repeated_disconnect_preserves_the_last_queue_slot(self);
        reliable_activity_streams_preserve_order_with_json_controls(self);
        WorkerLink blocked_sender;
        blocked_sender.start(self, attach("terminal"));
        for (unsigned index = 0; index < 64; ++index) CHECK(blocked_sender.send(control({{"type", "queued"}, {"payload", std::string(4096, 'x')}})));
        const auto failure_deadline = std::chrono::steady_clock::now() + 5s;
        while (blocked_sender.live() && std::chrono::steady_clock::now() < failure_deadline) std::this_thread::sleep_for(2ms);
        CHECK(!blocked_sender.live());
        const auto failure = blocked_sender.take_failure();
        CHECK(failure && failure->diagnostic == "Precise terminal admission failure");
        blocked_sender.stop();
        if (argc == 2 && std::string_view(argv[1]) == "--queue-contracts") return 0;
        if (argc != 3) return 2;
        const auto worker = std::filesystem::canonical(argv[1]);
        testing::LocalServer server(std::filesystem::canonical(argv[2]), 37896);
        game_exit_releases_server_slot(self, worker, server);
        WorkerLink owner, guest;
        const auto connect = [&](WorkerLink& link) {
            link.start(worker, attach("local", server.address()));
            const auto announced = wait(link, "bridge_server");
            CHECK(announced.at("id") == server.address() && announced.at("name") == "Bridge test");
            const auto player = wait(link, "welcome").at("player").get<unsigned>();
            CHECK(player >= 2);
            return player;
        };
        const auto owner_id = connect(owner);
        const auto guest_id = connect(guest);
        CHECK(owner_id != guest_id);
        PlayerState local;
        local.name = "Guest";
        local.menu = true;
        CHECK(guest.send(control({{"type", "state"}, {"state", write_state(local)}})));
        CHECK(guest.send(control({{"type", "time_ping"}, {"token", 81}})));
        CHECK(wait(guest, "time_pong").at("token") == 81);
        CHECK(guest.send(control({{"type", "online_queue"}, {"operation", "enqueue"}, {"mode", "versus"}})));
        CHECK(!wait(guest, "bridge_queue_error").at("text").get<std::string>().empty());
        const auto clock = [&] {
            CHECK(guest.send(control({{"type", "time_ping"}, {"token", 82}})));
            return wait(guest, "time_pong").at("server_time").get<double>();
        };
        local.menu = false;
        local.one_life = local.level_control = true;
        local.level = "downtown_story_01.xml|player";
        local.epoch = 1;
        const auto publish = [&](WorkerLink& link, std::string_view nickname) {
            local.name = nickname;
            CHECK(link.send(control({{"type", "state"}, {"state", write_state(local)}})));
        };
        publish(owner, "Owner");
        publish(guest, "Guest");
        CHECK(wait(guest, "peer").at("state").at("nickname") == "Owner");
        CHECK(wait(owner, "peer").at("state").at("nickname") == "Guest");
        const Json settings{{"name", "Bridge"}, {"mode", "team"}, {"route", "single"}, {"level", "DOWNTOWN_STORY_01"},
                            {"capacity", 2}, {"invite_only", false}};
        CHECK(owner.send(control({{"type", "lobby_create"}, {"settings", settings}})));
        const auto lobby = wait(owner, "lobby_state").at("lobby");
        CHECK(guest.send(control({{"type", "lobby_list"}, {"page", 0}})));
        CHECK(wait(guest, "lobby_directory").at("lobbies").size() == 1);
        CHECK(guest.send(control({{"type", "lobby_join"}, {"lobby", lobby.at("id")}})));
        static_cast<void>(wait(guest, "lobby_state"));
        for (auto* link : {&owner, &guest}) {
            CHECK(link->send(control({{"type", "lobby_ready"}, {"lobby", lobby.at("id")},
                {"settings_revision", lobby.at("settings_revision")}, {"ready", true}})));
        }
        const auto all_ready = [](const Json& state) {
            const auto& members = state.at("lobby").at("members");
            return members.size() == 2 && std::ranges::all_of(members, [](const Json& member) {
                return member.value("ready", false);
            });
        };
        while (!all_ready(wait(owner, "lobby_state"))) {}
        CHECK(owner.send(control({{"type", "lobby_start"}, {"lobby", lobby.at("id")},
            {"settings_revision", lobby.at("settings_revision")}})));
        const auto command = wait(owner, "load_level");
        CHECK(command.at("sequence") == wait(guest, "load_level").at("sequence"));
        const auto loaded = control({{"type", "level_loaded"}, {"sequence", command.at("sequence")}, {"error", ""}});
        CHECK(owner.send(loaded) && guest.send(loaded));
        const auto state = wait(owner, "one_life", "countdown").at("state");
        CHECK(state.at("players").size() == 2);
        const auto round = state.at("round");
        const auto prepared = control({{"type", "one_life_event"}, {"kind", "prepared"}, {"round", round}});
        CHECK(owner.send(prepared) && guest.send(prepared));
        static_cast<void>(wait(owner, "one_life", "running"));
        const auto release_of = [&](unsigned player) {
            return state.at("players").at(std::to_string(player)).at("release_at").get<double>();
        };
        const auto owner_at = release_of(owner_id);
        const auto guest_at = release_of(guest_id);
        const auto released = control({{"type", "one_life_event"}, {"kind", "released"}, {"round", round}});
        const auto deadline = std::chrono::steady_clock::now() + 5s;
        while (clock() < std::max(owner_at, guest_at) + .05) {
            CHECK(std::chrono::steady_clock::now() < deadline);
            std::this_thread::sleep_for(15ms);
        }
        CHECK(owner.send(released) && guest.send(released));
        const auto finished = [&](WorkerLink& link, double released_at) {
            CHECK(link.send(control({{"type", "one_life_event"}, {"kind", "finished"}, {"round", round}, {"epoch", 1},
                                     {"elapsed", .04}, {"occurred_at", released_at + .04}})));
        };
        finished(owner, owner_at);
        finished(guest, guest_at);
        CHECK(wait(owner, "one_life", "results").at("state").at("outcome") == "success");
        server.stop();
        CHECK(guest.send(control({{"type", "time_ping"}, {"token", 83}})));
        static_cast<void>(wait(guest, "bridge_reconnecting", {}, 20s));
        CHECK(guest.live());
        server.start();
        static_cast<void>(wait(guest, "welcome", {}, 30s));
        static_cast<void>(wait(owner, "welcome", {}, 30s));
        publish(owner, "Owner");
        publish(guest, "Guest");
        CHECK(wait(owner, "peer").at("state").at("level") == local.level);
        CHECK(guest.send(control({{"type", "time_ping"}, {"token", 84}})));
        CHECK(wait(guest, "time_pong").at("token") == 84);
        CHECK(guest.disconnect());
        static_cast<void>(wait(owner, "remove"));
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}