#include "worker_bridge.hpp"
#include "browser_return.hpp"

#include "protocol/activity_wire.hpp"
#include "network/bridge_pipe.hpp"
#include "gameplay/lobbies.hpp"
#include "master_client.hpp"
#include "network/online_request.hpp"
#include "protocol/online_wire.hpp"
#include "protocol/protocol.hpp"
#include "network/quic.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <deque>
#include <future>
#include <stdexcept>
#include <thread>
#include <utility>

namespace multiplayer {
namespace {

using Clock = std::chrono::steady_clock;
using namespace std::chrono_literals;
constexpr std::size_t maximum_server_name = 80;
constexpr std::size_t maximum_server_address = 255;

struct DiscordLogin {
    std::string master;
    std::string device;
    std::string session;
    std::string remembered;

    void close(bool forget = false) {
        if (forget && !remembered.empty()) {
            forget_discord(master, remembered);
            session.clear();
            device.clear();
            return;
        }
        if (device.empty() && session.empty()) return;
        const auto active = std::exchange(device, {});
        end_discord(master, active, std::exchange(session, {}));
    }

    ~DiscordLogin() {
        try {
            close();
        } catch (const std::exception&) {
            std::fputs("Could not close the Discord login. It will expire on the server.\n", stderr);
        }
    }
};

double seconds() noexcept {
    return std::chrono::duration<double>(Clock::now().time_since_epoch()).count();
}

std::uint32_t lobby_request_id(const Json& message) {
    return integer(message.value("lobby_request", Json{}), UINT32_MAX).value_or(0);
}

bool send_lobby_join(NetworkTransport& transport, Connection peer, std::uint64_t generation,
                     LobbyId lobby, std::string_view code, std::uint32_t request_id) {
    Json body{{"type", "lobby_join"}, {"lobby", lobby}};
    if (!code.empty()) body["code"] = code;
    if (request_id) body["lobby_request"] = request_id;
    const auto request = activity_control(generation, body);
    return request && transport.send(peer, *request, true);
}

const std::string& string(const Json& value, const char* key) {
    const auto found = value.find(key);
    if (found == value.end() || !found->is_string()) throw std::invalid_argument("Invalid worker request field");
    return found->get_ref<const std::string&>();
}

void pipe_send(HANDLE pipe, std::string_view data) {
    if (!write_packet(pipe, data)) throw std::runtime_error("Game process closed the worker channel");
}

bool master_request(std::string_view type) {
    return type == "online_queue_watch" || type == "online_queue" || type == "online_select"
        || type == "online_automatic" || type == "online_lobbies" || type == "online_join_lobby"
        || type == "online_resolve_lobby_code" || type == "online_cancel_lobby";
}

template<class T>
class PendingRequest {
public:
    template<class F, class... Args>
    void start(F function, Args... args) {
        stop_ = std::stop_source{};
        result_ = std::async(std::launch::async, function, MasterRequest{stop_.get_token()}, std::move(args)...);
    }

    bool valid() const { return result_.valid(); }
    bool ready() const { return valid() && result_.wait_for(0s) == std::future_status::ready; }
    T get() { return result_.get(); }
    void cancel() noexcept { stop_.request_stop(); }
    bool cancelled() const noexcept { return stop_.stop_requested(); }
    ~PendingRequest() { cancel(); }

private:
    std::stop_source stop_;
    std::future<T> result_;
};

class Bridge final : public TransportEvents {
public:
    Bridge(const std::filesystem::path& worker_directory, const Json& command, HANDLE output) : output_(output) {
        const auto role = string(command, "role");
        const auto outfit = integer(command.value("a", Json(0)), 255);
        if (!outfit || !valid_appearance(*outfit)) throw std::invalid_argument("Invalid appearance");
        outfit_ = *outfit;
        const auto resources = worker_directory.parent_path();
        verify_online_resource(resources / "motion/catalog.json", online_motion_catalog);
        verify_online_resource(resources / "motion/clips.bin", online_motion_clips);
        verify_online_resource(resources / "worker/hunter_geometry.json", online_hunter_geometry);
        verify_online_resource(resources / "worker/hunter_immunity.json", online_hunter_immunity);
        if (role == "online") {
            master_ = string(command, "master");
            credentials_ = string(command, "invite");
            if (master_.empty()) throw std::invalid_argument("Official play requires a master service address");
            preferred_node_ = command.value("preferred_node", std::string{});
            lobby_profile_ = read_state(command.value("profile", Json{})).value_or(PlayerState{});
            lobby_profile_.appearance = outfit_;
            const auto directory = command.value("initial_lobbies", Json{});
            if (directory.is_object()) request_lobbies(directory.value("page", 0u), lobby_request_id(directory));
            else request_online(command.value("node", std::string{}), command.value("automatic", false));
        } else if (role == "local") {
            local_address_ = string(command, "address");
            local_name_ = command.value("name", local_address_);
            if (local_address_.empty() || local_address_.size() > maximum_server_address
                || local_name_.empty() || local_name_.size() > maximum_server_name) {
                throw std::invalid_argument("Invalid local server address or name");
            }
            local_player_ = random_online_id();
            request_online({});
        } else {
            throw std::invalid_argument("Unknown network role");
        }
    }

    ~Bridge() override {
        cancel_requests();
        network_.reset();
    }

    void cancel_requests() noexcept {
        initial_directory_.cancel();
        initial_grant_.cancel();
        lobby_directory_.cancel();
        server_directory_.cancel();
        lobby_resolution_.cancel();
        destination_grant_.cancel();
        queue_request_.cancel();
    }

    bool tick() {
        poll_queue();
        poll_online_requests();
        poll_lobby_admission();
        if (online_pending_ && seconds() >= online_retry_at_) perform_online_request();
        if (!network_) return !ended_;
        network_->poll(*this);
        if (ended_) return false;
        if (!welcomed_ && server_ && seconds() >= deadline_) {
            network_->close(std::exchange(server_, 0), "Worker stopped", DisconnectCode::normal);
            online_failed(OnlineRequestError("Server connection timed out", "transport_timeout", true));
        }
        return !ended_;
    }

    bool accept(std::string_view bytes) {
        const auto value = read_control(bytes);
        const auto type = value ? value->value("type", Json{}) : Json{};
        if (type == "disconnect") {
            cancel_requests();
            if (server_ && network_) network_->close(server_, "Client left", DisconnectCode::normal);
            return false;
        }
        if (type.is_string() && master_request(type.get_ref<const std::string&>()) && !official()) {
            if (type == "online_queue") queue_failure("Matchmaking is available on official servers.");
            else if (type != "online_queue_watch") lobby_failure(lobby_request_id(*value), "This action is available on official servers.");
            return true;
        }
        if (type == "online_queue_watch") {
            watch_queue_ = value->value("enabled", Json{}) == true;
            if (watch_queue_) next_queue_poll_ = seconds();
            return true;
        }
        if (type == "online_queue") {
            queue_operation(*value);
            return true;
        }
        if (welcomed_ && type == "online_select") {
            request_server_switch(string(*value, "node"));
            return true;
        }
        if (welcomed_ && type == "online_refresh") {
            if (official() && !server_directory_.valid()) {
                server_directory_.start(request_online_directory, master_, credentials_);
            }
            return true;
        }
        if (welcomed_ && type == "online_automatic") {
            preferred_node_.clear();
            online_automatic_ = true;
            ready_manual_ = false;
            publish_online_server();
            return true;
        }
        if (type == "online_lobbies") {
            const auto page = integer(value->value("page", Json(0)), server_capacity_limit - 1);
            if (page) request_lobbies(*page, lobby_request_id(*value));
            return true;
        }
        if (type == "online_join_lobby" || type == "online_resolve_lobby_code") {
            dispatch_lobby_request(*value);
            return true;
        }
        if (type == "online_cancel_lobby") {
            cancel_lobby_join(lobby_request_id(*value));
            return true;
        }
        if (type == "state" && official()) {
            if (const auto state = read_state(value->value("state", Json{}))) lobby_profile_ = *state;
        }
        if ((!server_ || !welcomed_) && value && type.is_string() && lobby_request(type.get_ref<const std::string&>())) {
            lobby_failure(lobby_request_id(*value), "A server request is still in progress.");
            return true;
        }
        if (!network_ && value) {
            if (type == "online_select" && !online_pending_) request_online(string(*value, "node"));
            else if (type == "online_refresh" && !online_pending_) request_online({});
            else if (type == "online_automatic" && !online_pending_) {
                preferred_node_.clear();
                request_online({}, true);
            }
            return true;
        }
        if (server_ && welcomed_) {
            const auto scoped = scoped_server_ ? activity_request(activity_generation_, bytes) : std::optional(std::string(bytes));
            if (!scoped) throw std::runtime_error("Invalid gameplay request size or envelope");
            const bool reliable = bytes.starts_with('J') || bytes.starts_with("VHS1")
                || bytes.starts_with("VAI1") || bytes.starts_with("VAX1") || bytes.starts_with("VAK1")
                || (read_activity_datagram(bytes) && read_activity_datagram(bytes)->payload.starts_with("VHS1"));
            if (!network_->send(server_, *scoped, reliable) && reliable) {
                const auto peer = server_;
                network_->close(peer, "Reliable session control delivery failed", DisconnectCode::delivery);
                disconnected(peer, "Online reliable control delivery failed.", DisconnectOrigin::service, DisconnectCode::delivery);
            }
        }
        return true;
    }

private:
    bool official() const noexcept { return !master_.empty(); }

    struct ServerDestination {
        LobbyId lobby{};
        std::string node;
        std::string instance;
        std::string name;
        std::string code;
        std::string assignment;
        bool manual{};
        double expires_at{};
        std::uint32_t lobby_request{};
    };

    struct LobbyAdmission final : TransportEvents {
        LobbyAdmission(const ServerDestination& target, OnlineGrant grant, const PlayerState& profile)
            : target(target), ticket(std::move(grant.ticket)), transport(std::make_unique<QuicTransport>()),
              peer(transport->connect(grant.endpoint)), outfit(profile.appearance), deadline(seconds() + 10.) {
            PlayerState menu_profile;
            menu_profile.name = profile.name;
            menu_profile.appearance = profile.appearance;
            menu_profile.menu = true;
            menu_profile.level_control = profile.level_control;
            menu_profile.one_life = profile.one_life;
            menu_profile.hunter = profile.hunter;
            menu_profile.infection = profile.infection;
            state = write_state(menu_profile);
        }

        void connected(Connection id) override {
            if (id == peer && !transport->send(peer, control({{"type", "online_hello"},
                {"ticket", std::exchange(ticket, {})}, {"a", outfit}}), true)) {
                failure = "Could not send the lobby request.";
            }
        }

        void disconnected(Connection id) override { disconnected(id, "Server connection ended.", DisconnectOrigin::transport, DisconnectCode::unknown); }

        void disconnected(Connection id, std::string_view text, DisconnectOrigin, DisconnectCode code) override {
            if (id != peer || !failure.empty()) return;
            const auto error = online_disconnect_error(code, text);
            failure = error.what();
            reason = error.status(false, 0).value("reason", std::string{});
        }

        void message(Connection id, std::string_view bytes) override {
            if (id != peer || !failure.empty() || !reply.is_null() || !bytes.starts_with('J')) return;
            const auto message = read_control(bytes);
            if (!message) return;
            const auto type = message->value("type", Json{});
            if (type == "welcome" && welcome.empty()) {
                if (message->value("instance", std::string{}) != target.instance) {
                    failure = "Lobby unavailable. Refresh the list.";
                    return;
                }
                const auto initial_generation = activity_generation(*message);
                const auto player = integer(message->value("player", Json{}), UINT16_MAX);
                if (!initial_generation || !player || *player < 2 || message->value("server_session", Json{}) != true) {
                    failure = "Could not send the lobby request.";
                    return;
                }
                generation = *initial_generation;
                welcome = bytes;
                const auto request = activity_control(generation, {{"type", "state"}, {"state", state}});
                if (!request || !transport->send(peer, *request, true)) failure = "Could not send the lobby request.";
            } else if (type == "population" && !welcome.empty() && activity_generation(*message) == generation) {
                population = bytes;
            } else if (type == "session_ready" && !welcome.empty() && activity_generation(*message) == generation) {
                if (!send_lobby_join(*transport, peer, generation, target.lobby, target.code, target.lobby_request))
                    failure = "Could not send the lobby request.";
            } else if ((type == "lobby_error" || type == "lobby_state") && !welcome.empty()
                && activity_generation(*message) == generation
                && lobby_request_id(*message) == target.lobby_request) {
                const auto lobby = message->value("lobby", Json{});
                if (type == "lobby_error" || (lobby.is_object() && lobby.value("id", Json{}) == target.lobby)) reply = *message;
            }
        }

        ServerDestination target;
        std::string ticket;
        std::unique_ptr<NetworkTransport> transport;
        Connection peer;
        unsigned outfit;
        double deadline;
        Json state;
        std::uint64_t generation{};
        std::string welcome, population, failure, reason;
        Json reply;
    };

    bool request_transfer(ServerDestination target) {
        if ((!target.lobby && !online_ready_) || destination_ || destination_grant_.valid() || online_pending_) return false;
        destination_grant_.start(request_online_grant, master_, credentials_, target.node, target.instance, target.assignment);
        destination_ = std::move(target);
        return true;
    }

    void request_server_switch(std::string_view node) {
        if (!valid_online_id(node)) return;
        if (node == online_node_) {
            online_automatic_ = false;
            ready_manual_ = true;
            publish_online_server();
            return;
        }
        if (!request_transfer({0, std::string(node), {}, {}, {}, {}, true})) {
            server_failure("A server request is still in progress.");
        }
    }

    void queue_operation(const Json& value) {
        const auto operation = value.value("operation", std::string{});
        if (operation != "enqueue" && operation != "cancel" && operation != "accept" && operation != "decline") return;
        if (!online_ready_ && (operation == "enqueue" || operation == "accept")) {
            queue_failure("Connect to a server before searching or accepting.");
            return;
        }
        if (queue_operations_.size() >= 8) {
            queue_failure("A server request is still in progress.");
            return;
        }
        Json query{{"operation", operation}};
        for (const auto field : {"mode", "assignment"}) {
            if (const auto item = value.find(field); item != value.end() && item->is_string()) query[field] = *item;
        }
        if (operation == "cancel" || operation == "decline") {
            queue_retry_enqueue_ = false;
            queue_transfer_.clear();
            if (destination_ && !destination_->assignment.empty()) {
                destination_grant_.cancel();
                destination_.reset();
            }
            if (queue_request_.valid()) queue_request_.cancel();
            std::erase_if(queue_operations_, [](const Json& pending) {
                const auto op = pending.value("operation", "");
                return op == "enqueue" || op == "accept";
            });
        }
        queue_operations_.push_back(std::move(query));
    }

    void queue_failure(std::string_view text) {
        pipe_send(output_, control({{"type", "bridge_queue_error"}, {"text", text}}));
    }

    void poll_queue() {
        const auto now = seconds();
        if (queue_request_.valid()) {
            if (!queue_request_.ready()) return;
            if (queue_request_.cancelled()) {
                try { queue_request_.get(); }
                catch (const std::exception&) { return; }
                return;
            }
            try {
                auto reply = queue_request_.get();
                const auto operation = queue_current_request_.value("operation", "");
                if (operation == "enqueue"
                    && reply.value("error", Json{}) == "queue_requires_free_session"
                    && online_ready_ && queue_operations_.empty() && now < queue_enqueue_deadline_) {
                    queue_retry_enqueue_ = true;
                    next_queue_poll_ = now + .5;
                    return;
                }
                if (reply.value("error", Json{}) == "matchmaking_restricted" &&
                    (operation == "enqueue" || operation == "accept" || queue_state_ == "searching" || queue_state_ == "offer")) {
                    pipe_send(output_, control({{"type", "bridge_notice"}, {"code", "matchmaking_restricted"},
                        {"restricted_until", reply.value("restricted_until", Json{})}, {"server_now", reply.value("server_now", Json{})}}));
                }
                queue_state_ = reply.value("state", std::string{});
                if (queue_state_ == "joining") {
                    const auto offer = reply.value("offer", Json{});
                    const auto node = offer.value("node", std::string{});
                    const auto assignment = offer.value("id", std::string{});
                    const auto deadline = number(offer.value("expires", Json{}));
                    const auto server_now = number(reply.value("server_now", Json{}));
                    const auto remaining = deadline && server_now ? std::clamp(*deadline - *server_now, 0., 30.) : 0.;
                    if (remaining > 0 && node != online_node_ && online_ready_ && !assignment.empty() && queue_transfer_ != assignment
                        && request_transfer({0, node, offer.value("instance", std::string{}),
                            offer.value("server", std::string{}), {}, assignment, false, now + remaining})) queue_transfer_ = assignment;
                } else if (queue_state_ == "idle" || queue_state_ == "searching") {
                    queue_transfer_.clear();
                }
                reply["type"] = "bridge_queue";
                if (operation != "status" || queue_operations_.empty())
                    pipe_send(output_, control(reply));
            } catch (const OnlineRequestError& error) {
                if (!stop_for_moderation(error)) queue_failure(error.what());
            } catch (const std::exception& error) {
                queue_failure(error.what());
            }
            next_queue_poll_ = now + (queue_state_ == "searching" || queue_state_ == "offer" || queue_state_ == "joining" ? .5 : 2.);
        }
        if (!queue_operations_.empty()) {
            queue_retry_enqueue_ = false;
            queue_current_request_ = std::move(queue_operations_.front());
            queue_operations_.pop_front();
            queue_enqueue_deadline_ = now + 6.;
            queue_request_.start(request_match_queue, master_, credentials_, queue_current_request_);
        } else if (queue_retry_enqueue_) {
            if (now >= next_queue_poll_) {
                queue_retry_enqueue_ = false;
                queue_request_.start(request_match_queue, master_, credentials_, queue_current_request_);
            }
        } else if ((watch_queue_ || (!queue_state_.empty() && queue_state_ != "idle")) && now >= next_queue_poll_) {
            queue_current_request_ = {{"operation", "status"}};
            queue_request_.start(request_match_queue, master_, credentials_, queue_current_request_);
        }
    }

    void request_lobbies(unsigned page, std::uint32_t request_id) {
        if (lobby_directory_.valid()) {
            if (request_id) pending_lobby_directory_ = {page, request_id};
            return;
        }
        lobby_directory_request_ = request_id;
        lobby_directory_.start(request_online_lobbies, master_, credentials_, page);
    }

    void dispatch_lobby_request(const Json& value) {
        const auto request = lobby_request_id(value);
        if (!request) return;
        if ((lobby_resolution_.valid() && !resolving_request_) || (destination_grant_.valid() && !destination_)) {
            deferred_lobby_request_ = value;
            return;
        }
        if (lobby_resolution_.valid() || destination_ || online_pending_ || (server_ && !online_ready_)) {
            lobby_failure(request, "A server request is still in progress.");
            return;
        }
        if (value.value("type", Json{}) == "online_resolve_lobby_code") resolve_lobby_code(value);
        else request_lobby_join(value);
    }

    void request_lobby_join(const Json& value) {
        const auto request = lobby_request_id(value);
        const auto id = integer(value.value("lobby", Json{}), UINT32_MAX);
        const auto node = value.value("node", std::string{});
        const auto instance = value.value("instance", std::string{});
        const auto name = value.value("server", std::string{});
        const auto code = value.value("code", std::string{});
        if (!id || !*id || !valid_online_id(node) || instance.size() != 32 || name.size() > 80) {
            lobby_failure(request, "Lobby unavailable. Refresh the list.");
            return;
        }
        if (welcomed_ && node == online_node_) {
            if (instance != online_instance_) lobby_failure(request, "Lobby unavailable. Refresh the list.");
            else if (!send_lobby_join(*network_, server_, activity_generation_, *id, code, request))
                lobby_failure(request, "Could not send the lobby request.");
            return;
        }
        if (!request_transfer({*id, node, instance, name, code, {}, false, 0., request}))
            lobby_failure(request, "A server request is still in progress.");
    }

    void resolve_lobby_code(const Json& message) {
        const auto request = lobby_request_id(message);
        const auto input = message.value("code", Json{});
        const auto code = input.is_string() ? normalize_lobby_code(input.get_ref<const std::string&>()) : std::nullopt;
        if (!code) {
            lobby_failure(request, "Lobby code is invalid or expired.");
            return;
        }
        resolving_code_ = *code;
        resolving_request_ = request;
        lobby_resolution_.start(resolve_online_lobby, master_, credentials_, *code);
    }

    void lobby_failure(std::uint32_t request, std::string_view text, std::string_view reason = {}) {
        pipe_send(output_, control({{"type", "bridge_lobby_error"}, {"lobby_request", request}, {"text", text}, {"reason", reason}}));
    }

    void server_failure(std::string_view text) {
        pipe_send(output_, control({{"type", "bridge_server_error"}, {"text", text}}));
    }

    void cancel_lobby_join(std::uint32_t request) {
        if (!request) return;
        if (deferred_lobby_request_.is_object() && lobby_request_id(deferred_lobby_request_) == request)
            deferred_lobby_request_ = {};
        if (resolving_request_ == request) {
            lobby_resolution_.cancel();
            resolving_request_ = 0;
            resolving_code_.clear();
        }
        if (!destination_ || destination_->lobby_request != request) return;
        destination_grant_.cancel();
        lobby_admission_.reset();
        destination_.reset();
    }

    void poll_lobby_admission() {
        if (!lobby_admission_) return;
        auto& pending = *lobby_admission_;
        pending.transport->poll(pending);
        const auto request = pending.target.lobby_request;
        if (pending.failure.empty() && pending.reply.is_null() && seconds() < pending.deadline) return;
        if (!pending.failure.empty()) lobby_failure(request, pending.failure, pending.reason);
        else if (pending.reply.is_null()) lobby_failure(request, "Server connection timed out", "transport_timeout");
        else if (pending.reply.value("type", Json{}) == "lobby_error") {
            pending.reply["type"] = "bridge_lobby_error";
            pipe_send(output_, control(pending.reply));
        } else {
            if (server_ && network_) network_->close(server_, "Changing servers", DisconnectCode::protocol);
            if (welcomed_) pipe_send(output_, control({{"type", "bridge_server_switch"}}));
            server_ = pending.peer;
            network_ = std::move(pending.transport);
            online_node_ = ready_node_ = pending.target.node;
            online_instance_ = pending.target.instance;
            activity_generation_ = pending.generation;
            scoped_server_ = welcomed_ = previous_connection_ = online_ready_ = true;
            ready_manual_ = recovering_online_ = false;
            publish_online_server();
            pipe_send(output_, pending.welcome);
            if (!pending.population.empty()) pipe_send(output_, pending.population);
            pipe_send(output_, control(pending.reply));
        }
        lobby_admission_.reset();
        destination_.reset();
    }

    void poll_online_requests() {
        if (discard_network_) {
            network_.reset();
            discard_network_ = false;
        }
        if (server_directory_.ready()) {
            try {
                auto directory = server_directory_.get();
                online_nodes_ = directory.at("nodes");
                directory["type"] = "bridge_directory";
                pipe_send(output_, control(directory));
            } catch (const std::exception& error) {
                server_failure(error.what());
            }
        }
        if (lobby_directory_.ready()) {
            try {
                auto directory = lobby_directory_.get();
                directory["type"] = "bridge_lobbies";
                if (lobby_directory_request_) directory["lobby_request"] = lobby_directory_request_;
                pipe_send(output_, control(directory));
            } catch (const OnlineRequestError& error) {
                if (lobby_directory_request_) lobby_failure(lobby_directory_request_, error.what(),
                    error.status(false, 0).value("reason", std::string{}));
            } catch (const std::exception& error) {
                if (lobby_directory_request_) lobby_failure(lobby_directory_request_, error.what());
            }
            if (const auto queued = std::exchange(pending_lobby_directory_, {})) {
                request_lobbies(queued->first, queued->second);
            }
        }
        if (lobby_resolution_.ready()) {
            auto code = std::exchange(resolving_code_, {});
            const auto request = std::exchange(resolving_request_, 0);
            try {
                auto destination = lobby_resolution_.get();
                if (request) {
                    destination["code"] = std::move(code);
                    destination["lobby_request"] = request;
                    request_lobby_join(destination);
                }
            } catch (const OnlineRequestError& error) {
                if (request) lobby_failure(request, error.what(), error.status(false, 0).value("reason", std::string{}));
            } catch (const std::exception& error) {
                if (request) lobby_failure(request, error.what());
            }
        }
        if (destination_grant_.ready()) {
            try {
                auto grant = destination_grant_.get();
                if (!destination_) return;
                if (!destination_->assignment.empty() && (queue_transfer_ != destination_->assignment
                    || seconds() >= destination_->expires_at)) {
                    destination_.reset();
                    return;
                }
                if (destination_->lobby) {
                    lobby_admission_.emplace(*destination_, std::move(grant), lobby_profile_);
                    return;
                }
                auto transport = std::make_unique<QuicTransport>();
                const auto peer = transport->connect(grant.endpoint);
                const auto previous = std::exchange(server_, 0);
                if (previous && network_) network_->close(previous, "Changing servers", DisconnectCode::protocol);
                if (welcomed_) pipe_send(output_, control({{"type", "bridge_server_switch"}}));
                welcomed_ = previous_connection_ = false;
                online_ready_ = false;
                activity_generation_ = 0;
                online_node_ = destination_->node;
                network_ = std::move(transport);
                ticket_ = std::move(grant.ticket);
                server_ = peer;
                deadline_ = seconds() + 10.;
            } catch (const OnlineRequestError& error) {
                if (!destination_) return;
                if (destination_->lobby) {
                    const auto reason = error.status(false, 0).value("reason", std::string{});
                    if (reason == "node_unavailable" || reason == "node_not_found")
                        lobby_failure(destination_->lobby_request, "Lobby unavailable. Refresh the list.");
                    else lobby_failure(destination_->lobby_request, error.what(), reason);
                } else if (!destination_->assignment.empty()) queue_failure(error.what());
                else server_failure(error.what());
                destination_.reset();
            } catch (const std::exception& error) {
                if (!destination_) return;
                if (destination_->lobby) lobby_failure(destination_->lobby_request, error.what());
                else if (!destination_->assignment.empty()) queue_failure(error.what());
                else server_failure(error.what());
                destination_.reset();
            }
        }
        if (!lobby_resolution_.valid() && !destination_grant_.valid() && deferred_lobby_request_.is_object())
            dispatch_lobby_request(std::exchange(deferred_lobby_request_, {}));
    }

    void request_online(std::string_view node, bool automatic = false) {
        online_automatic_ = automatic;
        online_node_ = official() ? std::string(node) : local_address_;
        alternatives_.clear();
        next_alternative_ = 0;
        online_attempts_.reset(seconds());
        online_retry_at_ = seconds();
        online_pending_ = true;
    }

    void recover_online() {
        pipe_send(output_, control({{"type", "bridge_reconnecting"}}));
        welcomed_ = online_ready_ = false;
        online_instance_.clear();
        queue_retry_enqueue_ = false;
        std::erase_if(queue_operations_, [](const Json& query) {
            const auto operation = query.value("operation", "");
            return operation == "enqueue" || operation == "accept";
        });
        recovering_online_ = true;
        online_node_ = ready_node_;
        online_attempts_.reset(seconds());
        online_retry_at_ = seconds();
        online_pending_ = true;
    }

    void perform_online_request() {
        if (!initial_directory_.valid() && !initial_grant_.valid()) online_attempts_.begin();
        try {
            server_ = 0;
            network_.reset();
            if (!official()) connect_local();
            else {
                if (online_node_.empty()) {
                    if (!initial_directory_.valid()) initial_directory_.start(request_online_directory, master_, credentials_);
                    if (!initial_directory_.ready()) return;
                    directory();
                }
                if (!online_node_.empty()) {
                    if (!initial_grant_.valid())
                        initial_grant_.start(request_online_grant, master_, credentials_, online_node_, std::string{}, std::string{});
                    if (!initial_grant_.ready()) return;
                    join_online();
                }
            }
            online_pending_ = false;
        } catch (const OnlineRequestError& error) {
            online_failed(error);
        }
    }

    bool stop_for_moderation(const OnlineRequestError& error) {
        if (!error.moderation()) return false;
        pipe_send(output_, control(error.status(true, online_attempts_.count())));
        online_pending_ = false;
        ended_ = true;
        return true;
    }

    void online_failed(const OnlineRequestError& error) {
        if (stop_for_moderation(error)) return;
        if (destination_) {
            if (destination_->lobby) lobby_failure(destination_->lobby_request, error.what(),
                error.status(false, 0).value("reason", std::string{}));
            else if (!destination_->assignment.empty()) queue_failure(error.what());
            else server_failure(error.what());
            lobby_admission_.reset();
            destination_.reset();
            discard_network_ = true;
            if (!ready_node_.empty()) recover_online();
            return;
        }
        if (online_automatic_ && !recovering_online_ && error.try_other_node()) {
            if (next_alternative_ < alternatives_.size()) {
                online_node_ = alternatives_[next_alternative_++];
                status("Trying another server...");
                online_retry_at_ = seconds();
                online_pending_ = true;
                return;
            }
            pipe_send(output_, control(error.status(true, online_attempts_.count())));
            online_pending_ = false;
            ended_ = true;
            return;
        }
        const auto retry = online_attempts_.retry(error, seconds());
        pipe_send(output_, control(error.status(!retry, online_attempts_.count(), retry.value_or(0))));
        online_pending_ = retry.has_value();
        if (retry) online_retry_at_ = seconds() + *retry;
        else ended_ = true;
    }

    void directory() {
        auto result = initial_directory_.get();
        online_nodes_ = result.at("nodes");
        if (online_automatic_) {
            alternatives_ = online_candidates(online_nodes_, preferred_node_);
            if (alternatives_.empty()) {
                throw OnlineRequestError("No reachable compatible server has a free slot", "no_available_server", false);
            }
            online_node_ = alternatives_[next_alternative_++];
            return;
        }
        result["type"] = "bridge_directory";
        pipe_send(output_, control(result));
    }

    void join_online() {
        auto grant = initial_grant_.get();
        ticket_ = std::move(grant.ticket);
        connect_server(std::make_unique<QuicTransport>(), grant.endpoint);
    }

    void connect_local() {
        connect_server(std::make_unique<QuicTransport>(std::string{}, 1, ServerIdentity::unverified), local_address_);
    }

    void connect_server(std::unique_ptr<QuicTransport> transport, std::string_view endpoint) {
        network_ = std::move(transport);
        try {
            server_ = network_->connect(endpoint);
        } catch (const std::exception&) {
            throw OnlineRequestError("Could not start the server connection", "quic_connection_error", true);
        }
        deadline_ = seconds() + 10.;
    }

    void publish_online_server() {
        if (!official()) {
            pipe_send(output_, control({{"type", "bridge_server"}, {"id", local_address_}, {"name", local_name_},
                {"manual", true}}));
            return;
        }
        const auto node = std::ranges::find_if(online_nodes_, [this](const Json& value) {
            return value.value("id", std::string{}) == online_node_;
        });
        const auto& details = node == online_nodes_.end() ? Json::object() : *node;
        const bool manual = destination_ ? destination_->manual
            : online_ready_ || recovering_online_ ? ready_manual_ : !online_automatic_;
        pipe_send(output_, control({{"type", "bridge_server"}, {"id", online_node_},
            {"name", destination_ && !destination_->name.empty() ? destination_->name : details.value("name", online_node_)},
            {"manual", manual}}));
    }
    void status(std::string_view text, bool terminal = false) {
        pipe_send(output_, control({{"type", "bridge_status"}, {"text", text}, {"terminal", terminal}}));
    }

    void connected(Connection peer) override {
        if (peer != server_) return;
        activity_generation_ = 0;
        scoped_server_ = false;
        const auto hello = official()
            ? Json{{"type", "online_hello"}, {"ticket", std::exchange(ticket_, {})}, {"a", outfit_}}
            : open_admission_hello(local_player_, outfit_);
        if (!network_->send(peer, control(hello), true)) throw std::runtime_error("Could not send room handshake");
    }

    void disconnected(Connection peer, std::string_view reason, DisconnectOrigin, DisconnectCode code) override {
        if (peer != server_) return;
        server_ = 0;
        welcomed_ = false;
        online_ready_ = false;
        const auto context = official() && recovering_online_ ? OnlineConnectionContext::recovering : OnlineConnectionContext::connecting;
        const auto error = online_disconnect_error(code, reason, context);
        if (stop_for_moderation(error)) return;
        if (!previous_connection_ || destination_ || recovering_online_) {
            online_failed(error);
            return;
        }
        if (error.retryable() && !ready_node_.empty()) {
            recover_online();
            return;
        }
        status(reason, true);
        ended_ = true;
    }

    void disconnected(Connection peer) override {
        disconnected(peer, "Server connection ended.", DisconnectOrigin::transport, DisconnectCode::unknown);
    }

    void message(Connection peer, std::string_view bytes) override {
        if (peer != server_) return;
        if (!bytes.starts_with('J')) {
            if (welcomed_ && (read_activity_datagram(bytes) || read_activity_stream(bytes))) pipe_send(output_, bytes);
            return;
        }
        const auto message = read_control(bytes);
        if (!message) return;
        const auto type = message->value("type", Json{});
        if (type == "server_notice") {
            const auto code = message->value("code", Json{});
            const auto request = message->value("id", Json{});
            if (welcomed_ && code == "match_departure_warning" && request.is_string()) {
                const auto& id = request.get_ref<const std::string&>();
                if (id.size() == 32 && std::ranges::all_of(id, [](char value) {
                    return (value >= 'a' && value <= 'z') || (value >= '0' && value <= '9') || value == '-';
                })) pipe_send(output_, control({{"type", "bridge_notice"}, {"code", code}, {"id", request}}));
            }
            return;
        }
        if (type == "activity") {
            const auto generation = activity_generation(*message);
            if (!generation || *generation <= activity_generation_) return;
            activity_generation_ = *generation;
        }
        if (type == "welcome" && !welcomed_) {
            const auto id = integer(message->value("player", Json{}), UINT16_MAX);
            if (!id || *id < 2) throw std::runtime_error("Room sent an invalid player ID");
            welcomed_ = previous_connection_ = true;
            scoped_server_ = message->value("server_session", scoped_server_);
            if (scoped_server_) online_instance_ = message->value("instance", std::string{});
            publish_online_server();
        }
        if (type == "session_ready" && welcomed_ && activity_generation(*message) == activity_generation_) {
            ready_node_ = online_node_;
            if (destination_ && !destination_->lobby) {
                ready_manual_ = destination_->manual;
                destination_.reset();
            } else if (!recovering_online_) {
                ready_manual_ = !online_automatic_;
            }
            online_ready_ = true;
            recovering_online_ = false;
        }
        if (welcomed_ && (type == "welcome" || type == "peer" || type == "remove" || type == "time_pong"
#ifdef MULTIPLAYER_SIMULATION
            || type == "simulation_start" || type == "simulation_repair" || type == "simulation_error" || type == "simulation_epoch"
            || type == "simulation_release" || type == "simulation_stop"
#endif
            || type == "one_life" || type == "load_level" || type == "game_control" || type == "population"
            || type == "activity" || type == "lobby_directory" || type == "lobby_state" || type == "lobby_error"
            || type == "post_match_ready" || type == "post_match_done" || type == "post_match_clear"
            || type == "post_match_error")) {
            pipe_send(output_, bytes);
        }
    }

    HANDLE output_;
    std::unique_ptr<NetworkTransport> network_;
    std::string master_, credentials_;
    std::string local_address_, local_name_, local_player_;
    std::string ticket_;
    std::string online_node_;
    std::string online_instance_;
    std::string ready_node_;
    std::string preferred_node_;
    Json online_nodes_ = Json::array();
    std::vector<std::string> alternatives_;
    std::size_t next_alternative_{};
    OnlineRequestAttempts online_attempts_;
    double online_retry_at_{};
    bool online_automatic_{};
    bool online_pending_{};
    bool online_ready_{};
    bool ready_manual_{};
    bool recovering_online_{};
    bool discard_network_{};
    PendingRequest<Json> initial_directory_;
    PendingRequest<OnlineGrant> initial_grant_;
    PendingRequest<Json> lobby_directory_;
    std::uint32_t lobby_directory_request_{};
    std::optional<std::pair<unsigned, std::uint32_t>> pending_lobby_directory_;
    PendingRequest<Json> server_directory_;
    PendingRequest<Json> lobby_resolution_;
    std::string resolving_code_;
    std::uint32_t resolving_request_{};
    Json deferred_lobby_request_;
    PendingRequest<OnlineGrant> destination_grant_;
    std::optional<ServerDestination> destination_;
    std::optional<LobbyAdmission> lobby_admission_;
    PlayerState lobby_profile_;
    std::deque<Json> queue_operations_;
    PendingRequest<Json> queue_request_;
    Json queue_current_request_;
    double queue_enqueue_deadline_{};
    bool queue_retry_enqueue_{};
    std::string queue_state_;
    std::string queue_transfer_;
    double next_queue_poll_{};
    bool watch_queue_{};
    std::uint64_t activity_generation_{};
    bool scoped_server_{};
    Connection server_{};
    unsigned outfit_{};
    double deadline_ = seconds() + 10.;
    bool previous_connection_{};
    bool welcomed_{};
    bool ended_{};
};

}

int run_worker_bridge(const std::filesystem::path& worker_directory) {
    const auto input = GetStdHandle(STD_INPUT_HANDLE);
    const auto output = GetStdHandle(STD_OUTPUT_HANDLE);
    if (GetFileType(input) != FILE_TYPE_PIPE || GetFileType(output) != FILE_TYPE_PIPE) return 2;
    DiscordLogin discord;
    try {
        PipeReader reader;
        const PollTimer idle{std::chrono::duration<double>{network_poll_interval}};
        std::optional<Json> attach;
        const auto deadline = Clock::now() + 5s;
        while (!attach && !reader.closed() && Clock::now() < deadline) {
            if (const auto packet = reader.next(input)) {
                attach = read_control(*packet);
                break;
            }
            idle.wait();
        }
        if (!attach || attach->value("type", Json{}) != "attach") return 2;
        const bool login = string(*attach, "role") == "online" && string(*attach, "invite").empty();
        if (login) {
            discord.master = string(*attach, "master");
            discord.remembered = attach->value("remembered", std::string{});
            attach->erase("remembered");
            const bool resuming = !discord.remembered.empty();
            if (resuming) {
                discord.session = resume_discord(discord.master, discord.remembered);
                if (discord.session.empty()) {
                    pipe_send(output, control({{"type", "bridge_discord"}, {"revoked", true}}));
                    throw OnlineRequestError("Saved sign-in expired", "discord_expired", false);
                }
            } else {
                BrowserReturn browser;
                auto pair = begin_discord(discord.master, browser.address());
                discord.device = std::move(pair.device);
                pipe_send(output, control({{"type", "bridge_discord"}, {"url", pair.url}}));
                const auto expires = Clock::now() + 185s;
                while (discord.session.empty()) {
                    if (auto packet = reader.next(input)) {
                        const auto request = read_control(*packet);
                        if (request && request->value("type", "") == "disconnect") {
                            discord.close();
                            return 0;
                        }
                    }
                    if (reader.closed()) return 0;
                    if (Clock::now() >= expires)
                        throw OnlineRequestError("Discord sign-in expired", "discord_expired", false);
                    if (const auto result = browser.take()) {
                        if (!result->error.empty()) {
                            if (result->error == "denied")
                                throw OnlineRequestError("Discord sign-in was cancelled", "discord_expired", false);
                            throw OnlineRequestError("Discord sign-in failed on the server", "discord_unavailable", false);
                        }
                        auto authorization = poll_discord(discord.master, discord.device, result->code,
                            attach->value("remember", false));
                        discord.session = std::move(authorization.bearer);
                        discord.remembered = std::move(authorization.remembered);
                        if (discord.session.empty()) throw OnlineRequestError("Discord browser return was rejected", "discord_expired", false);
                    }
                    idle.wait();
                }
            }
            (*attach)["invite"] = discord.session;
            Json completed{{"type", "bridge_discord"}, {"url", ""}};
            if (!resuming && !discord.remembered.empty()) completed["remembered"] = discord.remembered;
            pipe_send(output, control(completed));
        }
        Bridge bridge(worker_directory, *attach, output);
        for (;;) {
            for (unsigned i = 0; i < 64; ++i) {
                const auto packet = reader.next(input);
                if (!packet) break;
                if (!bridge.accept(*packet)) {
                    const auto command = read_control(*packet);
                    discord.close(command && command->value("sign_out", false));
                    return 0;
                }
            }
            if (reader.closed() || !bridge.tick()) return 0;
            idle.wait();
        }
    } catch (const OnlineRequestError& error) {
        write_packet(output, control(error.status(true, 1, 0)));
        return 1;
    } catch (const std::exception& error) {
        write_packet(output, control({{"type", "bridge_status"}, {"text", error.what()}, {"terminal", true}}));
        return 1;
    }
}

}