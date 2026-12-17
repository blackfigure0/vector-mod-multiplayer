#pragma once

#include "transport.hpp"

#include <string_view>

namespace multiplayer {

enum class DisconnectOrigin { service, peer, transport };

class TransportEvents {
public:
    virtual ~TransportEvents() = default;
    virtual void connected(Connection) = 0;
    virtual void disconnected(Connection) = 0;
    virtual void disconnected(Connection id, std::string_view) { disconnected(id); }
    virtual void disconnected(Connection id, std::string_view reason, DisconnectOrigin) { disconnected(id, reason); }
    virtual void disconnected(Connection id, std::string_view text, DisconnectOrigin origin, DisconnectCode) {
        disconnected(id, text, origin);
    }
    virtual void message(Connection, std::string_view) = 0;
};

class NetworkTransport : public Transport {
public:
    virtual Connection connect(std::string_view address) = 0;
    virtual void poll(TransportEvents&) = 0;
};

}