#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <httplib.h>
#include <windows.h>
#include <winhttp.h>

#include "master_exchange.hpp"
#include "../test.hpp"

#include <future>
#include <memory>

using namespace multiplayer;
using namespace std::chrono_literals;

namespace {

template<class F>
void expect_cancel(F pending) {
    try {
        pending();
        CHECK(false);
    } catch (const OnlineRequestError& error) {
        CHECK(error.status(false, 0).at("reason") == "cancelled");
    }
}

void cancellation() {
    for (int retry = 1; retry <= 3; ++retry) {
        std::stop_source stop;
        int attempts = 0;
        std::promise<void> reached;
        auto work = std::async(std::launch::async, [&] {
            expect_cancel([&] {
                resolve_with_retry({stop.get_token()}, [&]() -> Json {
                    if (++attempts == retry) reached.set_value();
                    throw OnlineRequestError("Missing", "lobby_code_not_found", false, 404);
                });
            });
        });
        CHECK(reached.get_future().wait_for(4s) == std::future_status::ready);
        std::this_thread::sleep_for(20ms);
        stop.request_stop();
        CHECK(work.wait_for(500ms) == std::future_status::ready);
        work.get();
        CHECK(attempts == retry);
    }
    std::stop_source probes;
    int polls = 0;
    expect_cancel([&] {
        poll_probes({probes.get_token()}, [&] {
            ++polls;
            probes.request_stop();
            return false;
        });
    });
    CHECK(polls == 1);
    std::stop_source late;
    expect_cancel([&] {
        resolve_with_retry({late.get_token()}, [&] {
            late.request_stop();
            return Json{{"node", "obsolete"}};
        });
    });
    try {
        MasterRequest{{}, std::chrono::steady_clock::now() + 30ms}.wait(2s);
        CHECK(false);
    } catch (const OnlineRequestError& error) {
        CHECK(error.status(false, 0).at("reason") == "response_timeout");
    }
}

void stalled_http() {
    httplib::Server server;
    std::promise<void> arrived, release;
    auto gate = release.get_future();
    server.Post("/slow", [&](const httplib::Request&, httplib::Response& response) {
        arrived.set_value();
        gate.wait_for(3s);
        response.set_content("{}", "application/json");
    });
    server.Post("/ready", [](const httplib::Request&, httplib::Response& response) {
        response.set_content(R"({"ok":true})", "application/json");
    });
    const auto port = server.bind_to_any_port("127.0.0.1");
    CHECK(port > 0);
    std::jthread listener([&](std::stop_token stop) {
        std::stop_callback shutdown(stop, [&] { server.stop(); });
        server.listen_after_bind();
    });
    server.wait_until_ready();
    auto send = [&](const wchar_t* path, std::stop_token token) {
        using Handle = std::unique_ptr<void, decltype(&WinHttpCloseHandle)>;
        Handle session(WinHttpOpen(L"Test", WINHTTP_ACCESS_TYPE_NO_PROXY, nullptr, nullptr, WINHTTP_FLAG_ASYNC), WinHttpCloseHandle);
        Handle host(WinHttpConnect(session.get(), L"127.0.0.1", static_cast<INTERNET_PORT>(port), 0), WinHttpCloseHandle);
        Handle request(WinHttpOpenRequest(host.get(), L"POST", path, nullptr, nullptr, nullptr, 0), WinHttpCloseHandle);
        CHECK(request);
        return master_exchange({token}, request.get(), L"Content-Type: application/json", "{}");
    };
    CHECK(send(L"/ready", {}).at("ok") == true);
    std::stop_source stop;
    auto work = std::async(std::launch::async, [&] {
        expect_cancel([&] { send(L"/slow", stop.get_token()); });
    });
    CHECK(arrived.get_future().wait_for(3s) == std::future_status::ready);
    stop.request_stop();
    const auto status = work.wait_for(500ms);
    release.set_value();
    work.get();
    CHECK(status == std::future_status::ready);
}

}

int main() {
    return run_tests({cancellation, stalled_http});
}