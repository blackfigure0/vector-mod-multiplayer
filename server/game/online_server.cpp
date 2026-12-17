#include "online_server.hpp"

#include "gameplay/levels.hpp"
#include "local_certificate.hpp"
#include "online.hpp"
#include "network/quic.hpp"


#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <fstream>
#include <iostream>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <thread>

namespace multiplayer {
namespace {

using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;
using Milliseconds = std::chrono::duration<double, std::milli>;

constexpr auto moderation_interval = 250ms;
constexpr auto moderation_max_age = 1s;

Json read_document(const std::filesystem::path& file, size_t limit) {
    std::ifstream stream(file, std::ios::binary | std::ios::ate);
    const auto size = stream.tellg();
    if (size <= 0 || static_cast<size_t>(size) > limit) throw std::invalid_argument("Invalid server configuration size");
    stream.seekg(0);
    std::string bytes(static_cast<size_t>(size), '\0');
    if (!stream.read(bytes.data(), static_cast<std::streamsize>(bytes.size())) || stream.peek() != EOF) {
        throw std::runtime_error("Cannot read server configuration");
    }
    auto document = parse_json(bytes, limit);
    if (!document) throw std::invalid_argument("Invalid JSON in server files");
    return std::move(*document);
}

std::filesystem::path path(const std::filesystem::path& base, const Json& config, const char* key) {
    const auto& text = config.at(key).get_ref<const std::string&>();
    return base / std::filesystem::path(std::u8string_view(reinterpret_cast<const char8_t*>(text.data()), text.size()));
}

NodeAdmission admission_policy(const Json& document) {
    const auto name = document.value("admission", std::string("ticket"));
    if (name == "ticket") return NodeAdmission::ticket;
    if (name == "open") return NodeAdmission::open;
    throw std::invalid_argument("Set admission to ticket or open");
}

std::optional<std::filesystem::path> optional_path(const std::filesystem::path& base, const Json& document,
                                                   const char* key, bool required) {
    if (!required && !document.contains(key)) return {};
    return path(base, document, key);
}

struct ServerConfig {
    explicit ServerConfig(const std::filesystem::path& settings) {
        const auto base = std::filesystem::absolute(settings).parent_path();
        const auto document = read_document(settings, 16384);
        const auto rules = document.value("match_rules", Json::object());
        if (!rules.is_object()) throw std::invalid_argument("Expected a match_rules object");
        const auto setting = [&](const char* key, double& target, double minimum, double maximum) {
            if (!rules.contains(key)) return;
            const auto value = number(rules.at(key));
            if (!value || !std::isfinite(*value) || *value < minimum || *value > maximum)
                throw std::invalid_argument(std::string("Invalid match_rules.") + key);
            target = *value;
        };
        setting("last_map_seconds", match_rules.last_map_seconds, 1., 3600.);
        setting("first_map_speed", match_rules.first_map_speed, 1., 1.2);
        setting("later_map_speed", match_rules.later_map_speed, 1., 1.2);
        setting("ramp_progress", match_rules.ramp_progress, .1, 1.);
        setting("fallback_ramp_seconds", match_rules.fallback_ramp_seconds, 1., 600.);
        setting("recovery_speed", match_rules.recovery_speed, .9, 1.);
        setting("survivor_speed", match_rules.survivor_speed, 1., 1.2);
        setting("rear_reach_players", match_rules.rear_reach_players, 0., 10.);
        setting("pursuit_distance", match_rules.pursuit_distance, 250., 10000.);
        setting("pursuit_spacing", match_rules.pursuit_spacing, 0., 1000.);
        setting("pursuit_max_speed", match_rules.pursuit_max_speed, 1., 1.2);
        setting("recovery_seconds", match_rules.recovery_seconds, .1, 60.);
        setting("gap_players", match_rules.gap_players, .1, 50.);
        setting("player_width", match_rules.player_width, 1., 1000.);
        const auto admission = admission_policy(document);
        const bool ticketed = admission == NodeAdmission::ticket;
        const auto key = ticketed || document.contains("node_key")
            ? parse_node_key(document.at("node_key").get<std::string>()) : std::optional<NodeKey>(NodeKey{});
        const auto capacity = integer(document.value("capacity", Json(server_capacity_limit)), server_capacity_limit);
        const auto identity = [&](const char* field) {
            return ticketed ? document.at(field).get<std::string>() : document.value(field, std::string("local"));
        };
        node = {identity("node"), identity("region"), identity("room"), key.value_or(NodeKey{}), capacity.value_or(0),
                random_online_id(), admission};
        if (!key || !node.capacity || !valid_online_id(node.node) || !valid_online_id(node.region)
            || !valid_online_id(node.room)) throw std::invalid_argument("Invalid online room identity");
        address = ticketed ? document.at("listen").get<std::string>()
                           : document.value("listen", "0.0.0.0:" + std::to_string(local_server_port));
        if (ticketed || document.contains("certificate") || document.contains("private_key")) {
            certificate = path(base, document, "certificate").string();
            private_key = path(base, document, "private_key").string();
        } else {
            const auto generated = local_certificate_files(base);
            ensure_local_certificate(generated);
            certificate = generated.certificate.string();
            private_key = generated.private_key.string();
        }
        admin = optional_path(base, document, "admin", ticketed);
        if (admin) {
            central_policy = *admin;
            *central_policy += ".master";
        }
        require_fresh_central_policy = document.value("require_fresh_central_policy", false);
        if (require_fresh_central_policy && !admin) throw std::invalid_argument("A central policy requires an admin file");
        status = optional_path(base, document, "status", ticketed);
        if (document.contains("admin_status")) {
            admin_status = path(base, document, "admin_status").lexically_normal();
            const auto same = [&](const std::optional<std::filesystem::path>& other) {
                return other && *admin_status == other->lexically_normal();
            };
            if (same(status) || same(admin) || same(central_policy) ||
                *admin_status == std::filesystem::absolute(settings).lexically_normal() ||
                document.at("admin_status").get_ref<const std::string&>().empty()) {
                throw std::invalid_argument("Expected a separate admin status file");
            }
        }
        const auto name = document.value("mode", std::string("free_roam"));
        if (name != "free_roam" && name != "mixed")
            throw std::invalid_argument("Online servers have independent matches; replace the fixed mode with mixed");
#ifdef MULTIPLAYER_SIMULATION
        if (document.contains("simulation_directory")) simulation_directory = path(base, document, "simulation_directory");
        coin_spawn_chance = document.value("coin_spawn_chance", 1.f);
        if (!std::isfinite(coin_spawn_chance) || coin_spawn_chance < 0 || coin_spawn_chance > 1)
            throw std::invalid_argument("Coin spawn chance must be between zero and one");
#else
        if (document.contains("simulation_directory")) throw std::invalid_argument("This server build does not include shared simulation");
#endif
        auto catalog = optional_path(base, document, "series_sites", false);
        if (!catalog && document.contains("hunter_geometry")) {
            const auto local = path(base, document, "hunter_geometry").parent_path() / "series_sites.json";
            if (std::filesystem::exists(local)) catalog = local;
        }
        if (catalog) {
            verify_online_resource(*catalog, "327d858e82ae3facddf6cace640c6f20b8b4d778dcc476bbabbf2ae9c7ba75a0");
            score_sites = read_score_catalog(read_document(*catalog, 1024 * 1024));
        } else {
            std::cerr << "No series_sites configured. Native matches have no collectible scoring.\n";
        }
        if (document.contains("hunter_geometry") != document.contains("hunter_immunity"))
            throw std::invalid_argument("Both Hunter resource paths are required");
        if (document.contains("hunter_geometry")) {
            verify_online_resource(path(base, document, "hunter_geometry"), online_hunter_geometry);
            verify_online_resource(path(base, document, "hunter_immunity"), online_hunter_immunity);
            walls = read_document(path(base, document, "hunter_geometry"), 1024 * 1024);
            immunity = read_document(path(base, document, "hunter_immunity"), 1024 * 1024);
        }
    }

    OnlineNode node;
    std::string address;
    std::string certificate;
    std::string private_key;
    std::optional<std::filesystem::path> admin;
    std::optional<std::filesystem::path> central_policy;
    bool require_fresh_central_policy{};
    std::optional<std::filesystem::path> status;
    std::optional<std::filesystem::path> admin_status;
    MatchRules match_rules;
    std::shared_ptr<const ScoreCatalog> score_sites;
    Json walls, immunity;
#ifdef MULTIPLAYER_SIMULATION
    std::optional<std::filesystem::path> simulation_directory;
    float coin_spawn_chance{1.f};
#endif
};

uint64_t unix_seconds() {
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()).count());
}

struct TickTiming {
    double max_tick_ms{};
    double max_tick_late_ms{};
    std::vector<double> ticks;
    std::vector<double> delays;

    void record(Clock::duration late, Clock::duration work) {
        max_tick_ms = std::max(max_tick_ms, Milliseconds(work).count());
        max_tick_late_ms = std::max(max_tick_late_ms, Milliseconds(late).count());
        ticks.push_back(Milliseconds(work).count());
        delays.push_back(Milliseconds(late).count());
    }

    static double percentile(std::vector<double> samples, double fraction) {
        if (samples.empty()) return 0;
        std::ranges::sort(samples);
        return samples[static_cast<size_t>(fraction * (samples.size() - 1))];
    }
};

void write_status(const std::filesystem::path& file, const Json& report) {
    auto temporary = file;
    temporary += ".tmp";
    std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
    output << report.dump() << '\n';
    output.close();
    if (!output) {
        std::cerr << "Cannot write server status" << std::endl;
        return;
    }
    std::error_code error;
    std::filesystem::rename(temporary, file, error);
    if (error) std::cerr << "Cannot publish server status" << std::endl;
}

struct AdminStatus {
    bool accepting{};
    bool policy_ok{};
    Json local_bans = Json::array();
    Json central_bans = Json::array();
    std::string disconnect_id;
    std::string disconnect_result;
    std::string warning_id;
    std::string warning_result;
};

struct SessionCommand {
    std::string id;
    std::string player;
    Connection session;
    uint64_t expires;
};

std::optional<SessionCommand> session_command(const Json& command, const OnlineNode& node,
                                              std::string_view previous, uint64_t now) {
    if (!command.is_object()) return {};
    const auto id = command.value("id", Json{});
    const auto player = command.value("player", Json{});
    const auto session = integer(command.value("session", Json{}), UINT32_MAX);
    const auto expires = command.value("expires", Json{});
    if (!id.is_string() || !player.is_string() || !session || !*session || !expires.is_number_unsigned() ||
        command.value("instance", Json{}) != node.instance) return {};
    const auto& request_id = id.get_ref<const std::string&>();
    const auto& player_id = player.get_ref<const std::string&>();
    if (request_id.size() != 32 || !valid_online_id(request_id) || !valid_online_id(player_id) ||
        request_id == previous) return {};
    const auto expiry = expires.get<uint64_t>();
    if (expiry > now && expiry - now > 60) return {};
    return SessionCommand{request_id, player_id, static_cast<Connection>(*session), expiry};
}

void apply_disconnect(const Json& command, const OnlineNode& node, OnlineServer& server, AdminStatus& status, uint64_t now) {
    const auto request = session_command(command, node, status.disconnect_id, now);
    if (!request) return;
    status.disconnect_id = request->id;
    if (request->expires <= now) status.disconnect_result = "expired";
    else if (server.disconnect_session(request->player, request->session)) status.disconnect_result = "disconnected";
    else status.disconnect_result = "session_gone";
}

void apply_warning(const Json& command, const OnlineNode& node, OnlineServer& server, AdminStatus& status, uint64_t now) {
    const auto request = session_command(command, node, status.warning_id, now);
    if (!request) return;
    status.warning_id = request->id;
    if (request->expires <= now) {
        status.warning_result = "expired";
        return;
    }
    switch (server.warn_match_departure(request->player, request->session, request->id)) {
    case OnlineServer::NoticeDelivery::sent: status.warning_result = "sent"; break;
    case OnlineServer::NoticeDelivery::session_gone: status.warning_result = "session_gone"; break;
    case OnlineServer::NoticeDelivery::failed: status.warning_result = "delivery_failed"; break;
    }
}

struct StatusReports {
    Json heartbeat;
    std::optional<Json> detail;
    bool policy_ok{};
};

StatusReports capture_status(const ServerConfig& config, const OnlineServer& server, const AdminStatus& admin, uint64_t now,
                             const TickTiming& timing, double policy_read_ms, bool running = true) {
    Json invited_lobbies = Json::array();
    if (running) for (const auto& invite : server.gameplay().lobby_invitations()) {
        invited_lobbies.push_back({{"id", invite.id}, {"hash", online_sha256(invite.code)}});
    }
    StatusReports reports;
    reports.policy_ok = admin.policy_ok;
    reports.heartbeat = Json{{"node", config.node.node}, {"players", running ? server.player_count() : 0},
        {"capacity", config.node.capacity}, {"accepting", running && admin.accepting}, {"time", now},
        {"instance", config.node.instance}, {"api", online_api}, {"protocol", protocol_version},
        {"build", online_build}, {"resources", online_resources}, {"mode", "mixed"},
        {"lobbies", running ? server.gameplay().public_lobbies() : Json::array()},
        {"lobby_codes", std::move(invited_lobbies)}, {"presence", running ? server.active_players() : Json::array()},
        {"hunter", running && server.gameplay().hunter_available()},
        {"seat", running ? server.reservation_status() : Json{}},
        {"tick_p50_ms", TickTiming::percentile(timing.ticks, .50)},
        {"tick_p95_ms", TickTiming::percentile(timing.ticks, .95)},
        {"tick_p99_ms", TickTiming::percentile(timing.ticks, .99)},
        {"late_p99_ms", TickTiming::percentile(timing.delays, .99)},
        {"max_tick_ms", timing.max_tick_ms}, {"max_tick_late_ms", timing.max_tick_late_ms},
        {"policy_read_ms", policy_read_ms}};
    auto departures = server.departure_reports();
    if (!departures.empty()) reports.heartbeat["departures"] = std::move(departures);
    if (!config.admin_status) return reports;
    reports.detail = reports.heartbeat;
    reports.detail->erase("lobby_codes");
    reports.detail->erase("presence");
    reports.detail->erase("departures");
    const auto matches = running ? server.gameplay().active_matches() : Json::array();
    reports.detail->update(Json{{"schema", 1}, {"running", running}, {"policy_ok", admin.policy_ok},
        {"local_bans", admin.local_bans}, {"central_bans", admin.central_bans},
        {"roster", running ? server.admin_players() : Json::array()},
        {"match", matches.empty() ? Json{} : matches.front()}, {"matches", matches},
        {"start_level", nullptr}, {"minimum_players", nullptr},
        {"disconnect_id", admin.disconnect_id}, {"disconnect_result", admin.disconnect_result},
        {"warning_id", admin.warning_id}, {"warning_result", admin.warning_result}});
    return reports;
}

class StatusPublisher {
public:
    explicit StatusPublisher(const ServerConfig& config)
        : worker_([this, &config](std::stop_token stopping) { publish(config, stopping); }) {}

    void submit(StatusReports reports) {
        {
            std::scoped_lock lock(mutex_);
            pending_ = std::move(reports);
        }
        available_.notify_one();
    }

private:
    void publish(const ServerConfig& config, std::stop_token stopping) {
        bool policy_ok{};
        double previous_write_ms{};
        for (;;) {
            std::optional<StatusReports> reports;
            {
                std::unique_lock lock(mutex_);
                if (!available_.wait(lock, stopping, [this] { return pending_.has_value(); })) return;
                reports.swap(pending_);
            }
            if (policy_ok && !reports->policy_ok) std::cerr << "Moderation policy unavailable, closing admission." << std::endl;
            policy_ok = reports->policy_ok;
            const auto start = Clock::now();
            reports->heartbeat["previous_status_write_ms"] = previous_write_ms;
            if (config.status) write_status(*config.status, reports->heartbeat);
            if (reports->detail) {
                (*reports->detail)["previous_status_write_ms"] = previous_write_ms;
                write_status(*config.admin_status, *reports->detail);
            }
            previous_write_ms = Milliseconds(Clock::now() - start).count();
        }
    }

    std::mutex mutex_;
    std::condition_variable_any available_;
    std::optional<StatusReports> pending_;
    std::jthread worker_;
};

Json validated_moderation_list(Json list) {
    if (!list.is_array() || list.size() > 128) throw std::invalid_argument("Invalid moderation list");
    for (const auto& player : list) {
        if (!player.is_string() || !valid_online_id(player.get_ref<const std::string&>())) {
            throw std::invalid_argument("Invalid moderation player identifier");
        }
    }
    return list;
}

bool fresh_central_policy(uint64_t received, uint64_t now) {
    return received > now ? received - now <= 2 : now - received <= 8;
}

struct CentralPolicy {
    Json bans;
    Json reservation;
    uint64_t received{};
    bool departure_penalties_enabled{};
    Json departure_receipts;
    Json departure_warnings;
};

struct LocalPolicy {
    bool accepting;
    Json bans;
    Json kicks;
    Json disconnect;
    Json warning;
};

struct ModerationSnapshot {
    Clock::time_point read_started;
    double read_ms{};
    std::optional<LocalPolicy> local;
    std::optional<CentralPolicy> central;
};

class ModerationReader {
public:
    explicit ModerationReader(const ServerConfig& config)
        : config_(config), latest_(std::make_shared<const ModerationSnapshot>(read(true))),
          worker_([this](std::stop_token stopping) { refresh(stopping); }) {}

    std::shared_ptr<const ModerationSnapshot> latest() const { return latest_.load(); }

private:
    std::optional<CentralPolicy> read_central(const Json& admin, uint64_t now) {
        try {
            if (!std::filesystem::exists(*config_.central_policy)) {
                if (config_.require_fresh_central_policy || central_policy_seen_) return {};
                return CentralPolicy{validated_moderation_list(admin.value("master_ban", Json::array())), {}, 0, false, {}, {}};
            }
            central_policy_seen_ = true;
            const auto policy = read_document(*config_.central_policy, 16384);
            uint64_t received{};
            if (config_.require_fresh_central_policy || central_policy_time_ || policy.contains("instance") || policy.contains("time")) {
                const auto time = policy.value("time", Json{});
                if (policy.value("instance", Json{}) != config_.node.instance || !time.is_number_unsigned()) return {};
                received = time.get<uint64_t>();
                if (!received || received < central_policy_time_ || !fresh_central_policy(received, now)) return {};
            }
            auto bans = validated_moderation_list(policy.at("master_ban"));
            central_policy_time_ = received;
            return CentralPolicy{std::move(bans), policy.value("reservation", Json{}), received,
                policy.value("departure_penalties_enabled", false), policy.value("departure_receipts", Json{}),
                policy.value("departure_warnings", Json{})};
        } catch (const std::exception&) {
            return {};
        }
    }

    ModerationSnapshot read(bool startup) {
        ModerationSnapshot snapshot{};
        snapshot.read_started = Clock::now();
        if (!config_.admin) {
            snapshot.local = LocalPolicy{true, Json::array(), Json::array(), {}, {}};
            snapshot.central = CentralPolicy{Json::array(), {}, 0, false, {}, {}};
            return snapshot;
        }
        try {
            const auto admin = read_document(*config_.admin, 16384);
            snapshot.local = LocalPolicy{admin.at("accepting").get<bool>(),
                validated_moderation_list(admin.value("ban", Json::array())),
                validated_moderation_list(admin.value("kick", Json::array())),
                config_.admin_status ? admin.value("disconnect", Json{}) : Json{},
                config_.admin_status ? admin.value("match_departure_warning", Json{}) : Json{}};
            snapshot.central = read_central(admin, unix_seconds());
        } catch (const std::exception&) {
            if (startup) throw;
        }
        snapshot.read_ms = Milliseconds(Clock::now() - snapshot.read_started).count();
        return snapshot;
    }

    void refresh(std::stop_token stopping) {
        std::mutex mutex;
        std::condition_variable_any timer;
        std::unique_lock lock(mutex);
        while (!stopping.stop_requested()) {
            timer.wait_until(lock, stopping, Clock::now() + moderation_interval, [] { return false; });
            if (!stopping.stop_requested()) latest_.store(std::make_shared<const ModerationSnapshot>(read(false)));
        }
    }

    const ServerConfig& config_;
    bool central_policy_seen_{};
    uint64_t central_policy_time_{};
    std::atomic<std::shared_ptr<const ModerationSnapshot>> latest_;
    std::jthread worker_;
};

void apply_moderation(const ModerationSnapshot& snapshot, bool changed, const OnlineNode& node, OnlineServer& server,
                      AdminStatus& status, Clock::time_point now, uint64_t wall_time) {
    const bool local_ok = snapshot.local && now - snapshot.read_started < moderation_max_age;
    const bool policy_ok = local_ok && snapshot.central &&
        (!snapshot.central->received || fresh_central_policy(snapshot.central->received, wall_time));
    const bool policy_recovered = policy_ok && !status.policy_ok;
    const bool was_accepting = status.accepting;
    status.policy_ok = policy_ok;
    status.accepting = status.policy_ok && snapshot.local->accepting;
    server.accepting(status.accepting);
    if (was_accepting && !status.accepting) server.apply_reservation({});
    if ((!changed && !policy_recovered) || !local_ok) return;
    const auto& local = *snapshot.local;
    status.local_bans = local.bans;
    if (status.policy_ok) status.central_bans = snapshot.central->bans;
    auto bans = status.local_bans.get<std::set<std::string, std::less<>>>();
    for (const auto& player : status.central_bans) bans.insert(player.get<std::string>());
    server.replace_bans(std::move(bans));
    for (const auto& player : local.kicks) server.kick(player.get_ref<const std::string&>());
    if (status.policy_ok) {
        server.apply_departure_policy(snapshot.central->departure_penalties_enabled, snapshot.central->departure_receipts,
                                      snapshot.central->departure_warnings);
        if (status.accepting) server.apply_reservation(snapshot.central->reservation);
    }
    apply_disconnect(local.disconnect, node, server, status, wall_time);
    apply_warning(local.warning, node, server, status, wall_time);
}

}

void serve_online(const std::filesystem::path& settings, const std::function<bool()>& stopping) {
    auto config = ServerConfig(settings);
    QuicTransport transport;
    OnlineServer server(transport, config.node);
#ifdef MULTIPLAYER_SIMULATION
    if (config.simulation_directory) server.gameplay().set_simulation(SimulationContent::load(*config.simulation_directory, config.coin_spawn_chance));
#endif
    try {
        if (config.status && std::filesystem::exists(*config.status)) {
            const auto previous = read_document(*config.status, 65536);
            if (previous.value("node", Json{}) == config.node.node && previous.contains("departures"))
                server.restore_departures(previous.at("departures"));
        }
    } catch (const std::exception&) {
        std::cerr << "Cannot restore matchmaking departures from the previous node status." << std::endl;
    }
    server.gameplay().set_match_rules(config.match_rules);
    server.gameplay().set_score_sites(std::move(config.score_sites));
    if (!config.walls.is_null()) server.gameplay().set_hunter_geometry(std::move(config.walls), std::move(config.immunity));
    AdminStatus admin;
    ModerationReader moderation(config);
    auto applied_policy = moderation.latest();
    apply_moderation(*applied_policy, true, config.node, server, admin, Clock::now(), unix_seconds());
    transport.listen(config.address, config.certificate, config.private_key, config.node.capacity);
    std::cout << "Online server " << config.node.node << " listening on " << config.address << std::endl;
    StatusPublisher publisher(config);

    auto next_tick = Clock::now();
    auto next_status = next_tick;
    TickTiming timing;
    const auto interval = std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(room_tick_interval));
    while (!stopping()) {
        const auto before_poll = Clock::now();
        const auto wall_time = unix_seconds();
        server.set_time(std::chrono::duration<double>(before_poll.time_since_epoch()).count(), wall_time);
        auto policy = moderation.latest();
        apply_moderation(*policy, policy != applied_policy, config.node, server, admin, before_poll, wall_time);
        applied_policy = std::move(policy);
        transport.poll(server);
        const auto now = Clock::now();
        if (now >= next_tick) {
            server.tick(std::chrono::duration<double>(now.time_since_epoch()).count(), wall_time);
            timing.record(now - next_tick, Clock::now() - before_poll);
            next_tick = std::max(next_tick + interval, now + 1ms);
        }
        const auto departure_changed = server.take_departure_change();
        if (now >= next_status || departure_changed) {
            publisher.submit(capture_status(config, server, admin, wall_time, timing, applied_policy->read_ms));
            timing = {};
            next_status = now + 1s;
        }
        transport.wait_for_events(std::min(next_tick, next_status));
    }
    publisher.submit(capture_status(config, server, admin, unix_seconds(), timing, applied_policy->read_ms, false));
}

}