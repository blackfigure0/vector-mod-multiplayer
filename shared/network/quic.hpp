#pragma once

#include "network_transport.hpp"

#include <chrono>
#include <memory>
#include <string>

namespace multiplayer {

enum class ServerIdentity { verified, unverified };

class QuicTransport final : public NetworkTransport {
public:
    explicit QuicTransport(std::string trust_file = {}, unsigned connections = 1,
                           ServerIdentity identity = ServerIdentity::verified);
    ~QuicTransport() override;

    void listen(std::string_view endpoint, const std::string& certificate, const std::string& key,
                unsigned connections);
    Connection connect(std::string_view endpoint) override;
    void poll(TransportEvents&) override;
    void wait_for_events(std::chrono::steady_clock::time_point deadline);
    bool send(Connection, std::string_view, bool reliable) override;
    void close(Connection, const char*) override;
    void close(Connection, const char*, DisconnectCode) override;
    bool admit(Connection) override;

private:
    struct Implementation;
    std::unique_ptr<Implementation> impl_;
};

}