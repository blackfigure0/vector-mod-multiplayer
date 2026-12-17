#pragma once

#include "master_client.hpp"
#include "network/online_request.hpp"

#include <thread>

namespace multiplayer {

Json master_exchange(const MasterRequest&, void* handle, const std::wstring& headers, std::string payload);

template<class Poll>
void poll_probes(const MasterRequest& request, Poll poll) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(1500);
    while (std::chrono::steady_clock::now() < deadline) {
        request.check();
        if (poll()) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    request.check();
}

template<class Resolve>
Json resolve_with_retry(const MasterRequest& request, Resolve resolve) {
    for (unsigned attempt = 0;; ++attempt) {
        request.check();
        try {
            auto result = resolve();
            request.check();
            return result;
        } catch (const OnlineRequestError& error) {
            if (!error.lobby_code_not_found() || attempt >= 3) throw;
            request.wait(std::chrono::seconds(1));
        }
    }
}

}