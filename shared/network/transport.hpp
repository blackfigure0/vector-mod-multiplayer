#pragma once

#include <cstdint>
#include <string_view>

namespace multiplayer {

using Connection = std::uint32_t;

enum class DisconnectCode : std::uint64_t {
    normal = 0, admission = 1, moderation = 2, capacity = 3, protocol = 4,
    delivery = 5, transport = 6, duplicate_identity = 7, closed = 8, banned = 9,
    unknown = UINT64_MAX
};

class Transport {
public:
    virtual ~Transport() = default;
    virtual bool send(Connection, std::string_view bytes, bool reliable) = 0;
    virtual void close(Connection, const char* reason) = 0;
    virtual void close(Connection id, const char* text, DisconnectCode) { close(id, text); }
    virtual bool admit(Connection) { return true; }
};

}