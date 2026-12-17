#include "quic.hpp"
#include "protocol/online_wire.hpp"

#define NOMINMAX
#include <msquic.h>

#include <algorithm>
#include <atomic>
#include <charconv>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <mutex>
#include <stdexcept>

namespace multiplayer {
namespace {

constexpr unsigned max_pending_events = 2048;
constexpr size_t max_peer_pending_bytes = 128 * 1024;
constexpr unsigned max_peer_pending_events = 160;
constexpr unsigned max_peer_sends = 160;

std::string_view disconnect_text(uint64_t code) {
    switch (static_cast<DisconnectCode>(code)) {
    case DisconnectCode::normal: return "Online connection closed normally.";
    case DisconnectCode::admission: return "Online admission rejected or expired.";
    case DisconnectCode::moderation: return "Online connection removed by moderator.";
    case DisconnectCode::capacity: return "Online server capacity exhausted.";
    case DisconnectCode::protocol: return "Online protocol or message budget rejected.";
    case DisconnectCode::delivery: return "Online reliable control delivery failed.";
    case DisconnectCode::transport: return "Online network or TLS connection failed.";
    case DisconnectCode::duplicate_identity: return "Online identity is still connected. Waiting for its previous connection to close.";
    case DisconnectCode::closed: return "Online room is not accepting players.";
    case DisconnectCode::banned: return "Online access banned.";
    case DisconnectCode::unknown: break;
    }
    return "Online connection rejected with an unknown reason.";
}

void require(QUIC_STATUS status, const char* operation) {
    if (QUIC_FAILED(status)) {
        throw std::runtime_error(std::string(operation) + " (QUIC status " + std::to_string(status) + ")");
    }
}

std::pair<std::string, uint16_t> split_endpoint(std::string_view endpoint) {
    const auto split = endpoint.rfind(':');
    if (!split || split == endpoint.npos || endpoint.size() > 260) {
        throw std::invalid_argument("Expected QUIC hostname:port");
    }
    auto name = endpoint.substr(0, split);
    if (name.front() == '[' && name.back() == ']') {
        name.remove_prefix(1);
        name.remove_suffix(1);
    }
    const auto value = endpoint.substr(split + 1);
    uint16_t port{};
    const auto end = value.data() + value.size();
    const auto parsed = std::from_chars(value.data(), end, port);
    if (parsed.ec != std::errc{} || parsed.ptr != end || !port || name.empty()
        || !std::ranges::all_of(name, [](char ch) {
            return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9')
                || ch == '.' || ch == '-' || ch == ':';
        })) throw std::invalid_argument("Invalid QUIC endpoint");
    return {std::string(name), port};
}

struct Send final {
    explicit Send(std::string_view value, bool reliable) {
        if (reliable) {
            bytes.push_back(static_cast<char>(value.size() >> 8));
            bytes.push_back(static_cast<char>(value.size() & 255));
        }
        bytes.append(value);
        buffer = {static_cast<uint32_t>(bytes.size()), reinterpret_cast<uint8_t*>(bytes.data())};
    }

    std::string bytes;
    QUIC_BUFFER buffer{};
};

}

struct QuicTransport::Implementation {
    enum class Event { connected, closed, message };
    struct Peer {
        Implementation& transport;
        const Connection id;
        HQUIC connection{};
        HQUIC tx{};
        std::atomic<HQUIC> rx{};
        std::atomic<bool> connected{};
        std::atomic<uint16_t> datagram_limit{};
        std::atomic<unsigned> sending{};
        std::atomic<uint64_t> close_code{};
        std::atomic<bool> local_shutdown{};
        std::atomic<bool> peer_shutdown{};
        std::atomic<uint64_t> transport_status{};
        std::string partial{};
        size_t pending_bytes{};
        unsigned pending_events{};
        std::optional<QUIC_ADDR> pending_address{};
    };
    struct Ingress {
        double updated{};
        double tokens{};
    };
    struct Notice {
        Event type;
        std::shared_ptr<Peer> peer;
        std::string payload;
    };

    Implementation(std::string trust, ServerIdentity identity) : trust_file(std::move(trust)), identity(identity) {
        require(MsQuicOpen2(&api), "Open MsQuic");
        const QUIC_REGISTRATION_CONFIG options{"Vector", QUIC_EXECUTION_PROFILE_LOW_LATENCY};
        if (const auto status = api->RegistrationOpen(&options, &registration); QUIC_FAILED(status)) {
            MsQuicClose(api);
            require(status, "Open QUIC registration");
        }
    }

    ~Implementation() {
        if (listener) api->ListenerClose(listener);
        for (;;) {
            std::shared_ptr<Peer> peer;
            {
                const std::scoped_lock lock(mutex);
                if (peers.empty()) break;
                peer = peers.begin()->second;
            }
            api->ConnectionShutdown(peer->connection, QUIC_CONNECTION_SHUTDOWN_FLAG_NONE, 0);
            reap(peer);
        }
        if (client) api->ConfigurationClose(client);
        if (server) api->ConfigurationClose(server);
        api->RegistrationClose(registration);
        MsQuicClose(api);
    }

    QUIC_BUFFER alpn() const noexcept {
        return {static_cast<uint32_t>(online_alpn.size()),
                const_cast<uint8_t*>(reinterpret_cast<const uint8_t*>(online_alpn.data()))};
    }

    void configure(HQUIC& handle, const QUIC_CREDENTIAL_CONFIG& credentials) {
        if (handle) return;
        QUIC_SETTINGS settings{};
        settings.IsSet.IdleTimeoutMs = TRUE;
        settings.IdleTimeoutMs = 12000;
        settings.IsSet.HandshakeIdleTimeoutMs = TRUE;
        settings.HandshakeIdleTimeoutMs = 5000;
        settings.IsSet.KeepAliveIntervalMs = TRUE;
        settings.KeepAliveIntervalMs = 2500;
        settings.IsSet.PeerUnidiStreamCount = TRUE;
        settings.PeerUnidiStreamCount = 1;
        settings.IsSet.DatagramReceiveEnabled = TRUE;
        settings.DatagramReceiveEnabled = TRUE;
        const auto protocol = alpn();
        HQUIC candidate{};
        require(api->ConfigurationOpen(registration, &protocol, 1, &settings, sizeof(settings), nullptr, &candidate),
                "Configure QUIC");
        const auto result = api->ConfigurationLoadCredential(candidate, &credentials);
        if (QUIC_FAILED(result)) {
            api->ConfigurationClose(candidate);
            require(result, "Load QUIC credentials");
        }
        handle = candidate;
    }

    void listen(std::string_view endpoint, const std::string& certificate, const std::string& key, unsigned limit) {
        if (listener || !limit || limit > server_capacity_limit) throw std::invalid_argument("Invalid listener capacity");
        const auto [host, port] = split_endpoint(endpoint);
        QUIC_ADDR address{};
        if (!QuicAddrFromString(host.c_str(), port, &address) || QuicAddrGetPort(&address) != port) {
            throw std::invalid_argument("QUIC listen address must be an IPv4 or IPv6 address");
        }
        QUIC_CERTIFICATE_FILE files{key.c_str(), certificate.c_str()};
        QUIC_CREDENTIAL_CONFIG credentials{};
        credentials.Type = QUIC_CREDENTIAL_TYPE_CERTIFICATE_FILE;
        credentials.CertificateFile = &files;
        configure(server, credentials);
        capacity = limit;
        const auto protocol = alpn();
        require(api->ListenerOpen(registration, listener_callback, this, &listener), "Open QUIC listener");
        require(api->ListenerStart(listener, &protocol, 1, &address), "Listen on QUIC endpoint");
    }

    Connection connect(std::string_view endpoint) {
        const auto [host, port] = split_endpoint(endpoint);
        QUIC_CREDENTIAL_CONFIG credentials{};
        credentials.Flags = QUIC_CREDENTIAL_FLAG_CLIENT;
        if (identity == ServerIdentity::unverified) {
            credentials.Flags |= QUIC_CREDENTIAL_FLAG_NO_CERTIFICATE_VALIDATION;
        } else if (!trust_file.empty()) {
            credentials.Flags |= QUIC_CREDENTIAL_FLAG_SET_CA_CERTIFICATE_FILE
                | QUIC_CREDENTIAL_FLAG_USE_TLS_BUILTIN_CERTIFICATE_VALIDATION;
            credentials.CaCertificateFile = trust_file.c_str();
        }
        configure(client, credentials);
        const auto peer = reserve();
        if (!peer) throw std::runtime_error("QUIC connection limit reached");
        const auto opened = api->ConnectionOpen(registration, connection_callback, peer.get(), &peer->connection);
        if (QUIC_FAILED(opened)) {
            discard(peer->id);
            require(opened, "Open QUIC connection");
        }
        const auto started = api->ConnectionStart(peer->connection, client, QUIC_ADDRESS_FAMILY_UNSPEC, host.c_str(), port);
        if (QUIC_FAILED(started)) {
            reap(peer);
            require(started, "Start QUIC connection");
        }
        return peer->id;
    }

    bool admit_address(QUIC_ADDR address) {
        QuicAddrSetPort(&address, 0);
        const auto bucket = QuicAddrHash(&address) % ingress.size();
        const auto now = std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
        const std::scoped_lock lock(mutex);
        auto& limit = ingress[bucket];
        limit.tokens = limit.updated == 0 ? 24. : std::min(24., limit.tokens + (now - limit.updated) * 8.);
        limit.updated = now;
        if (limit.tokens < 1) return false;
        limit.tokens -= 1;
        return true;
    }

    std::shared_ptr<Peer> reserve(std::optional<QUIC_ADDR> remote = std::nullopt) {
        const std::scoped_lock lock(mutex);
        if (next == UINT32_MAX) return {};
        if (remote) {
            constexpr unsigned pending_limit = 24;
            constexpr unsigned address_limit = 12;
            unsigned pending = 0;
            unsigned from_address = 0;
            for (const auto& [id, peer] : peers) {
                if (peer->pending_address) {
                    ++pending;
                    if (QuicAddrGetFamily(&*peer->pending_address) == QuicAddrGetFamily(&*remote)
                        && QuicAddrCompareIp(&*peer->pending_address, &*remote)) ++from_address;
                }
            }
            if (pending >= pending_limit || from_address >= address_limit) return {};
        } else if (peers.size() >= capacity) {
            return {};
        }
        auto peer = std::shared_ptr<Peer>(new Peer{*this, next++});
        peer->pending_address = remote;
        peers.emplace(peer->id, peer);
        return peer;
    }

    bool admit(Connection id) {
        const std::scoped_lock lock(mutex);
        const auto found = peers.find(id);
        if (found == peers.end() || !found->second->connected) return false;
        if (!found->second->pending_address) return true;
        const auto admitted = std::ranges::count_if(peers, [](const auto& entry) {
            return !entry.second->pending_address;
        });
        if (admitted >= capacity) return false;
        found->second->pending_address.reset();
        return true;
    }

    void discard(Connection id) {
        const std::scoped_lock lock(mutex);
        peers.erase(id);
    }

    void reap(const std::shared_ptr<Peer>& peer) {
        const auto tx = std::exchange(peer->tx, nullptr);
        const auto rx = peer->rx.exchange(nullptr);
        if (tx) api->StreamClose(tx);
        if (rx) api->StreamClose(rx);
        api->ConnectionClose(peer->connection);
        discard(peer->id);
    }

    bool queue(Peer& peer, Event type, std::string_view payload = {}) {
        const std::scoped_lock lock(mutex);
        const auto found = peers.find(peer.id);
        if (found == peers.end()) return false;
        if (type == Event::message && (notices.size() >= max_pending_events
            || peer.pending_events >= max_peer_pending_events || peer.pending_bytes + payload.size() > max_peer_pending_bytes)) {
            return false;
        }
        const bool was_empty = notices.empty();
        notices.push_back({type, found->second, std::string(payload)});
        peer.pending_bytes += payload.size();
        ++peer.pending_events;
        if (was_empty) notice_ready.notify_one();
        return true;
    }

    void wait_for_events(std::chrono::steady_clock::time_point deadline) {
        std::unique_lock lock(mutex);
        notice_ready.wait_until(lock, deadline, [this] { return !notices.empty(); });
    }

    std::optional<Notice> next_notice() {
        const std::scoped_lock lock(mutex);
        if (notices.empty()) return {};
        auto notice = std::move(notices.front());
        notices.pop_front();
        notice.peer->pending_bytes -= notice.payload.size();
        --notice.peer->pending_events;
        return notice;
    }

    void poll(TransportEvents& handler) {
        for (unsigned index = 0; index < 256; ++index) {
            auto event = next_notice();
            if (!event) break;
            const auto id = event->peer->id;
            switch (event->type) {
            case Event::connected: handler.connected(id); break;
            case Event::message: handler.message(id, event->payload); break;
            case Event::closed:
                {
                    const auto code = event->peer->close_code.load();
                    auto reason = std::string(disconnect_text(code));
                    if (event->peer->transport_status) reason += " Status " + std::to_string(event->peer->transport_status.load()) + ".";
                    const auto origin = event->peer->local_shutdown ? DisconnectOrigin::service
                        : event->peer->peer_shutdown ? DisconnectOrigin::peer : DisconnectOrigin::transport;
                    handler.disconnected(id, reason, origin, static_cast<DisconnectCode>(code));
                }
                reap(event->peer);
                break;
            }
        }
    }

    bool receive_stream(Peer& peer, const QUIC_STREAM_EVENT& event) {
        for (uint32_t index = 0; index < event.RECEIVE.BufferCount; ++index) {
            const auto& buffer = event.RECEIVE.Buffers[index];
            const auto* data = reinterpret_cast<const char*>(buffer.Buffer);
            auto bytes = std::string_view(data, buffer.Length);
            while (!bytes.empty()) {
                if (peer.partial.size() < 2) {
                    const auto count = std::min(bytes.size(), 2 - peer.partial.size());
                    peer.partial.append(bytes.substr(0, count));
                    bytes.remove_prefix(count);
                    if (peer.partial.size() < 2) continue;
                }
                const size_t size = (static_cast<uint8_t>(peer.partial[0]) << 8) | static_cast<uint8_t>(peer.partial[1]);
                if (!size || size > max_control_size) return false;
                const auto count = std::min(bytes.size(), 2 + size - peer.partial.size());
                peer.partial.append(bytes.substr(0, count));
                bytes.remove_prefix(count);
                if (peer.partial.size() == 2 + size) {
                    if (!queue(peer, Event::message, std::string_view(peer.partial).substr(2))) return false;
                    peer.partial.clear();
                }
            }
        }
        return true;
    }

    bool send(Connection id, std::string_view contents, bool reliable) {
        const auto peer = find(id);
        if (!peer || !peer->connected || contents.empty() || contents.size() > max_control_size) return false;
        if (!reliable && contents.size() > std::min<unsigned>(max_datagram_size, peer->datagram_limit.load())) return false;
        if (peer->sending.load() >= (reliable ? max_peer_sends : max_peer_sends - 32)) return false;
        if (reliable && !peer->tx && !open_stream(*peer)) return false;

        auto payload = std::make_unique<Send>(contents, reliable);
        ++peer->sending;
        const auto status = reliable
            ? api->StreamSend(peer->tx, &payload->buffer, 1, QUIC_SEND_FLAG_NONE, payload.get())
            : api->DatagramSend(peer->connection, &payload->buffer, 1, QUIC_SEND_FLAG_NONE, payload.get());
        if (QUIC_FAILED(status)) {
            --peer->sending;
            return false;
        }
        payload.release();
        return true;
    }

    bool open_stream(Peer& peer) {
        if (QUIC_FAILED(api->StreamOpen(peer.connection, QUIC_STREAM_OPEN_FLAG_UNIDIRECTIONAL,
                                      stream_callback, &peer, &peer.tx))) return false;
        if (QUIC_SUCCEEDED(api->StreamStart(peer.tx, QUIC_STREAM_START_FLAG_IMMEDIATE))) return true;
        api->StreamClose(std::exchange(peer.tx, nullptr));
        return false;
    }

    std::shared_ptr<Peer> find(Connection id) {
        const std::scoped_lock lock(mutex);
        const auto found = peers.find(id);
        return found != peers.end() ? found->second : nullptr;
    }

    static void shutdown(Peer& peer, DisconnectCode code = DisconnectCode::protocol) noexcept {
        peer.local_shutdown = true;
        peer.connected = false;
        peer.close_code = static_cast<uint64_t>(code);
        peer.transport.api->ConnectionShutdown(peer.connection, QUIC_CONNECTION_SHUTDOWN_FLAG_NONE, static_cast<uint64_t>(code));
    }

    static QUIC_STATUS QUIC_API listener_callback(HQUIC, void* context, QUIC_LISTENER_EVENT* event) noexcept {
        if (event->Type != QUIC_LISTENER_EVENT_NEW_CONNECTION) return QUIC_STATUS_SUCCESS;
        auto& self = *static_cast<Implementation*>(context);
        try {
            if (!self.admit_address(*event->NEW_CONNECTION.Info->RemoteAddress)) return QUIC_STATUS_CONNECTION_REFUSED;
            const auto peer = self.reserve(*event->NEW_CONNECTION.Info->RemoteAddress);
            if (!peer) return QUIC_STATUS_CONNECTION_REFUSED;
            peer->connection = event->NEW_CONNECTION.Connection;
            self.api->SetCallbackHandler(peer->connection, reinterpret_cast<void*>(connection_callback), peer.get());
            const auto status = self.api->ConnectionSetConfiguration(peer->connection, self.server);
            if (QUIC_FAILED(status)) self.discard(peer->id);
            return status;
        } catch (...) {
            return QUIC_STATUS_OUT_OF_MEMORY;
        }
    }

    static QUIC_STATUS QUIC_API connection_callback(HQUIC, void* context, QUIC_CONNECTION_EVENT* event) noexcept {
        auto& peer = *static_cast<Peer*>(context);
        auto& transport = peer.transport;
        try {
            switch (event->Type) {
            case QUIC_CONNECTION_EVENT_CONNECTED:
                peer.connected = true;
                transport.queue(peer, Event::connected);
                break;
            case QUIC_CONNECTION_EVENT_PEER_STREAM_STARTED: {
                const auto stream = event->PEER_STREAM_STARTED.Stream;
                if (!(event->PEER_STREAM_STARTED.Flags & QUIC_STREAM_OPEN_FLAG_UNIDIRECTIONAL) || peer.rx.load()) {
                    transport.api->StreamClose(stream);
                    shutdown(peer);
                } else {
                    peer.rx = stream;
                    transport.api->SetCallbackHandler(stream, reinterpret_cast<void*>(stream_callback), &peer);
                }
                break;
            }
            case QUIC_CONNECTION_EVENT_DATAGRAM_STATE_CHANGED:
                peer.datagram_limit = event->DATAGRAM_STATE_CHANGED.SendEnabled ? event->DATAGRAM_STATE_CHANGED.MaxSendLength : 0;
                break;
            case QUIC_CONNECTION_EVENT_DATAGRAM_RECEIVED: {
                const auto& bytes = *event->DATAGRAM_RECEIVED.Buffer;
                if (peer.connected && bytes.Length && bytes.Length <= max_datagram_size && bytes.Buffer[0] != 'J') {
                    transport.queue(peer, Event::message, {reinterpret_cast<const char*>(bytes.Buffer), bytes.Length});
                }
                break;
            }
            case QUIC_CONNECTION_EVENT_DATAGRAM_SEND_STATE_CHANGED:
                if (QUIC_DATAGRAM_SEND_STATE_IS_FINAL(event->DATAGRAM_SEND_STATE_CHANGED.State)) {
                    delete static_cast<Send*>(event->DATAGRAM_SEND_STATE_CHANGED.ClientContext);
                    --peer.sending;
                }
                break;
            case QUIC_CONNECTION_EVENT_SHUTDOWN_INITIATED_BY_TRANSPORT:
                peer.close_code = static_cast<uint64_t>(DisconnectCode::transport);
                peer.transport_status = static_cast<uint64_t>(event->SHUTDOWN_INITIATED_BY_TRANSPORT.Status);
                break;
            case QUIC_CONNECTION_EVENT_SHUTDOWN_INITIATED_BY_PEER:
                peer.peer_shutdown = true;
                peer.close_code = event->SHUTDOWN_INITIATED_BY_PEER.ErrorCode;
                break;
            case QUIC_CONNECTION_EVENT_SHUTDOWN_COMPLETE:
                peer.connected = false;
                transport.queue(peer, Event::closed);
                break;
            default: break;
            }
        } catch (...) {
            shutdown(peer);
        }
        return QUIC_STATUS_SUCCESS;
    }

    static QUIC_STATUS QUIC_API stream_callback(HQUIC, void* context, QUIC_STREAM_EVENT* event) noexcept {
        auto& peer = *static_cast<Peer*>(context);
        try {
            switch (event->Type) {
            case QUIC_STREAM_EVENT_RECEIVE:
                if (!peer.transport.receive_stream(peer, *event)) shutdown(peer);
                break;
            case QUIC_STREAM_EVENT_SEND_COMPLETE:
                delete static_cast<Send*>(event->SEND_COMPLETE.ClientContext);
                --peer.sending;
                break;
            case QUIC_STREAM_EVENT_PEER_SEND_ABORTED:
            case QUIC_STREAM_EVENT_PEER_SEND_SHUTDOWN:
            case QUIC_STREAM_EVENT_PEER_RECEIVE_ABORTED:
                shutdown(peer);
                break;
            default: break;
            }
        } catch (...) {
            shutdown(peer);
        }
        return QUIC_STATUS_SUCCESS;
    }

    const QUIC_API_TABLE* api{};
    HQUIC registration{};
    HQUIC client{};
    HQUIC server{};
    HQUIC listener{};
    std::string trust_file;
    ServerIdentity identity;
    std::mutex mutex;
    std::condition_variable notice_ready;
    std::array<Ingress, 64> ingress{};
    std::map<Connection, std::shared_ptr<Peer>> peers;
    std::deque<Notice> notices;
    Connection next = 1;
    unsigned capacity = 1;
};

QuicTransport::QuicTransport(std::string trust_file, unsigned connections, ServerIdentity identity) {
    if (!connections || connections > max_players) throw std::invalid_argument("Invalid QUIC client capacity");
    if (identity == ServerIdentity::unverified && !trust_file.empty())
        throw std::invalid_argument("An unverified server identity cannot use a trust file");
    impl_ = std::make_unique<Implementation>(std::move(trust_file), identity);
    impl_->capacity = connections;
}
QuicTransport::~QuicTransport() = default;

void QuicTransport::listen(std::string_view endpoint, const std::string& certificate, const std::string& key, unsigned limit) {
    impl_->listen(endpoint, certificate, key, limit);
}

Connection QuicTransport::connect(std::string_view endpoint) { return impl_->connect(endpoint); }
void QuicTransport::poll(TransportEvents& handler) { impl_->poll(handler); }
void QuicTransport::wait_for_events(std::chrono::steady_clock::time_point deadline) {
    impl_->wait_for_events(deadline);
}

bool QuicTransport::send(Connection connection, std::string_view bytes, bool reliable) {
    return impl_->send(connection, bytes, reliable);
}

bool QuicTransport::admit(Connection id) { return impl_->admit(id); }

void QuicTransport::close(Connection id, const char* reason) {
    close(id, reason, DisconnectCode::protocol);
}

void QuicTransport::close(Connection id, const char*, DisconnectCode code) {
    if (const auto peer = impl_->find(id)) Implementation::shutdown(*peer, code);
}

}