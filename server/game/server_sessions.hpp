#pragma once

#include "room.hpp"

#include <memory>

namespace multiplayer {

struct MatchGroup;

struct ServerSession {
    PlayerId player{};
    std::string identity;
    unsigned appearance{};
    std::optional<PlayerState> state;
    std::uint32_t activity{};
    std::uint64_t generation{};
    bool entered_activity_level{};
    std::shared_ptr<MatchGroup> match_group;
    bool post_match_notified{};
    std::uint32_t menu_population_revision{};
    std::string verified_name;
};

enum class SessionAdmission { accepted, duplicate_identity, full, invalid, exhausted };

class ServerSessions {
public:
    explicit ServerSessions(unsigned capacity, PlayerId first_player = 2);
    SessionAdmission admit(Connection, std::string identity, unsigned appearance);
    void disconnected(Connection);
    ServerSession* find(Connection);
    const ServerSession* find(Connection) const;
    std::size_t size() const noexcept { return sessions_.size(); }
    unsigned capacity() const noexcept { return capacity_; }
    std::vector<Connection> connections() const;

private:
    unsigned capacity_;
    std::uint32_t next_player_ = 2;
    std::map<Connection, ServerSession> sessions_;
    std::map<std::string, PlayerId, std::less<>> identities_;
};

}