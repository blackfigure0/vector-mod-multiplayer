#include "server_sessions.hpp"

#include <algorithm>
#include <stdexcept>

namespace multiplayer {

ServerSessions::ServerSessions(unsigned capacity, PlayerId first_player) : capacity_(capacity), next_player_(first_player) {
    if (!capacity || capacity > UINT16_MAX - 1 || !first_player) throw std::invalid_argument("Invalid server session capacity");
}

SessionAdmission ServerSessions::admit(Connection connection, std::string identity, unsigned appearance) {
    if (!connection || identity.empty() || identity.size() > 64 || !valid_appearance(appearance)
        || !std::ranges::all_of(identity, [](unsigned char ch) {
            return (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '-';
        })) return SessionAdmission::invalid;
    if (sessions_.contains(connection) || std::ranges::any_of(sessions_, [&](const auto& entry) {
            return entry.second.identity == identity;
        })) return SessionAdmission::duplicate_identity;
    if (sessions_.size() >= capacity_) return SessionAdmission::full;
    auto known = identities_.find(identity);
    if (known == identities_.end()) {
        if (next_player_ > UINT16_MAX) return SessionAdmission::exhausted;
        known = identities_.emplace(identity, static_cast<PlayerId>(next_player_++)).first;
    }
    sessions_.emplace(connection, ServerSession{known->second, std::move(identity), appearance, {}, 0, 0, false, {}, false});
    return SessionAdmission::accepted;
}

void ServerSessions::disconnected(Connection connection) {
    sessions_.erase(connection);
}

ServerSession* ServerSessions::find(Connection connection) {
    const auto found = sessions_.find(connection);
    return found == sessions_.end() ? nullptr : &found->second;
}

const ServerSession* ServerSessions::find(Connection connection) const {
    const auto found = sessions_.find(connection);
    return found == sessions_.end() ? nullptr : &found->second;
}

std::vector<Connection> ServerSessions::connections() const {
    std::vector<Connection> result;
    result.reserve(sessions_.size());
    for (const auto& [connection, session] : sessions_) result.push_back(connection);
    return result;
}

}