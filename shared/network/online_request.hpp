#pragma once

#include "protocol/protocol.hpp"
#include "transport.hpp"

#include <optional>
#include <stdexcept>

namespace multiplayer {

struct OnlineConnectionSummary {
    std::string node;
    std::string name;
    bool manual{};
    std::optional<unsigned> ping_ms;
    std::optional<unsigned> connected_players;
    unsigned capacity{};
};

class OnlineRequestError final : public std::runtime_error {
public:
    OnlineRequestError(std::string message, std::string reason, bool retryable,
                       unsigned http_status = 0, unsigned windows_error = 0);
    Json status(bool terminal, unsigned attempt, unsigned retry_seconds = 0) const;
    unsigned http_status() const noexcept { return http_status_; }
    bool retryable() const noexcept { return retryable_; }
    bool moderation() const noexcept { return reason_ == "online_banned" || reason_ == "moderation"; }
    bool try_other_node() const noexcept;
    bool lobby_code_not_found() const noexcept { return http_status_ == 404 && reason_ == "lobby_code_not_found"; }

private:
    std::string reason_;
    bool retryable_;
    unsigned http_status_, windows_error_;
};

Json decode_master_response(unsigned status, std::string_view body);
enum class OnlineConnectionContext { connecting, recovering };
OnlineRequestError online_disconnect_error(DisconnectCode code, std::string_view reason,
    OnlineConnectionContext context = OnlineConnectionContext::connecting);
bool available_online_node(const Json& node);
std::vector<std::string> online_candidates(const Json& nodes, std::string_view preferred);

class OnlineRequestAttempts final {
public:
    void reset(double now) noexcept;
    void begin() noexcept { ++attempt_; }
    std::optional<unsigned> retry(const OnlineRequestError&, double now) const noexcept;
    unsigned count() const noexcept { return attempt_; }

private:
    unsigned attempt_{};
    double deadline_{};
};

}