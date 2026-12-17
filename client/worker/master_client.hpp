#pragma once

#include <chrono>
#include <stop_token>
#include <string>
#include <string_view>
#include "protocol/protocol.hpp"

namespace multiplayer {

struct MasterRequest {
    std::stop_token stop;
    std::chrono::steady_clock::time_point deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);

    void check() const;
    void wait(std::chrono::milliseconds delay) const;
};

struct DiscordStart {
    std::string device;
    std::string url;
};

DiscordStart begin_discord(std::string_view url, std::string_view callback);
struct DiscordAuthorization {
    std::string bearer;
    std::string remembered;
};

DiscordAuthorization poll_discord(std::string_view url, std::string_view device, std::string_view code, bool remember);
std::string resume_discord(std::string_view url, std::string_view remembered);
void forget_discord(std::string_view url, std::string_view remembered);
void end_discord(std::string_view url, std::string_view device, std::string_view session);

struct OnlineGrant {
    std::string endpoint;
    std::string ticket;
};

Json request_online_directory(const MasterRequest& request, std::string_view url, std::string_view invite);
Json request_online_lobbies(const MasterRequest& request, std::string_view url, std::string_view invite, unsigned page);
Json resolve_online_lobby(const MasterRequest& request, std::string_view url, std::string_view invite, std::string_view code);
Json request_match_queue(const MasterRequest& request, std::string_view url, std::string_view invite, const Json& query);
OnlineGrant request_online_grant(const MasterRequest& request, std::string_view url, std::string_view invite, std::string_view node,
                                 std::string_view instance = {}, std::string_view assignment = {});

}