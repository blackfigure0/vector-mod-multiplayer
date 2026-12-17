#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <winhttp.h>

#include "master_client.hpp"
#include "master_exchange.hpp"
#include "network/online_request.hpp"
#include "protocol/online_wire.hpp"
#include "network/quic.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <memory>
#include <condition_variable>
#include <mutex>
#include <atomic>
#include <stdexcept>

namespace multiplayer {

void MasterRequest::check() const {
    if (stop.stop_requested()) throw OnlineRequestError("Request cancelled", "cancelled", false);
    if (std::chrono::steady_clock::now() >= deadline)
        throw OnlineRequestError("Online service response timed out", "response_timeout", true);
}

void MasterRequest::wait(std::chrono::milliseconds delay) const {
    check();
    std::condition_variable_any wake;
    std::mutex mutex;
    std::unique_lock lock(mutex);
    wake.wait_until(lock, stop, std::min(deadline, std::chrono::steady_clock::now() + delay), [] { return false; });
    check();
}

namespace {

struct InternetCloser {
    void operator()(void* handle) const noexcept { WinHttpCloseHandle(handle); }
};

using Internet = std::unique_ptr<void, InternetCloser>;

bool valid_secret(std::string_view invite) noexcept {
    return invite.size() == 64 && std::ranges::all_of(invite, [](char ch) {
        return (ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f');
    });
}

OnlineRequestError network_error(const char* operation) {
    const auto code = GetLastError();
    const bool retryable = code == ERROR_WINHTTP_TIMEOUT || code == ERROR_WINHTTP_NAME_NOT_RESOLVED
        || code == ERROR_WINHTTP_CANNOT_CONNECT || code == ERROR_WINHTTP_CONNECTION_ERROR
        || code == ERROR_WINHTTP_RESEND_REQUEST;
    return OnlineRequestError(operation, "https_error", retryable, 0, code);
}

struct Exchange {
    std::unique_ptr<void, decltype(&CloseHandle)> ready{CreateEventW(nullptr, FALSE, FALSE, nullptr), CloseHandle};
    std::string payload;
    std::array<char, 8192> buffer{};
    std::atomic<DWORD> error{}, count{};

    using Owner = std::shared_ptr<Exchange>;

    static void CALLBACK notify(HINTERNET, DWORD_PTR context, DWORD event, void* data, DWORD size) noexcept {
        auto* owner = reinterpret_cast<Owner*>(context);
        if (!owner) return;
        if (event == WINHTTP_CALLBACK_STATUS_HANDLE_CLOSING) {
            delete owner;
            return;
        }
        const auto state = *owner;
        switch (event) {
        case WINHTTP_CALLBACK_STATUS_REQUEST_ERROR: state->error = static_cast<WINHTTP_ASYNC_RESULT*>(data)->dwError; break;
        case WINHTTP_CALLBACK_STATUS_READ_COMPLETE: state->count = size; break;
        case WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE:
        case WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE: break;
        default: return;
        }
        SetEvent(state->ready.get());
    }

    static DWORD_PTR bind(HINTERNET handle, const Owner& state) {
        auto owner = std::make_unique<Owner>(state);
        auto context = reinterpret_cast<DWORD_PTR>(owner.get());
        constexpr DWORD flags = WINHTTP_CALLBACK_FLAG_HANDLES | WINHTTP_CALLBACK_FLAG_REQUEST_ERROR
            | WINHTTP_CALLBACK_FLAG_SENDREQUEST_COMPLETE | WINHTTP_CALLBACK_FLAG_HEADERS_AVAILABLE
            | WINHTTP_CALLBACK_FLAG_READ_COMPLETE;
        if (!state->ready || !WinHttpSetOption(handle, WINHTTP_OPTION_CONTEXT_VALUE, &context, sizeof(context))
            || WinHttpSetStatusCallback(handle, notify, flags, 0) == WINHTTP_INVALID_STATUS_CALLBACK)
            throw network_error("Could not monitor the online request");
        owner.release();
        return context;
    }

    void complete(const MasterRequest& budget, BOOL started) const {
        if (!started) throw network_error("Could not reach the online service over HTTPS");
        std::stop_callback wake(budget.stop, [this] { SetEvent(ready.get()); });
        budget.check();
        const auto remaining = std::chrono::ceil<std::chrono::milliseconds>(budget.deadline - std::chrono::steady_clock::now());
        const auto result = WaitForSingleObject(ready.get(), static_cast<DWORD>(std::max(0LL, remaining.count())));
        budget.check();
        if (result != WAIT_OBJECT_0 || error.load()) {
            if (error.load()) SetLastError(error.load());
            throw network_error("Could not complete the online request");
        }
    }
};

Json response(HINTERNET request, Exchange& state, MasterRequest budget) {
    DWORD status{};
    DWORD bytes = sizeof(status);
    if (!WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                             WINHTTP_HEADER_NAME_BY_INDEX, &status, &bytes, WINHTTP_NO_HEADER_INDEX)) {
        throw network_error("Could not read the online service response");
    }
    budget.deadline = std::min(budget.deadline, std::chrono::steady_clock::now() + std::chrono::seconds(5));
    std::string body;
    for (;;) {
        budget.check();
        try {
            state.complete(budget, WinHttpReadData(request, state.buffer.data(), static_cast<DWORD>(state.buffer.size()), nullptr));
        } catch (const OnlineRequestError&) {
            if (status != 200 && !budget.stop.stop_requested()) return decode_master_response(status, {});
            throw;
        }
        const auto count = state.count.load();
        if (!count) break;
        if (body.size() + count > 24576) {
            if (status != 200) return decode_master_response(status, {});
            throw OnlineRequestError("Malformed online service response", "invalid_response", false, status);
        }
        body.append(state.buffer.data(), count);
    }
    return decode_master_response(status, body);
}

}

Json master_exchange(const MasterRequest& budget, HINTERNET request, const std::wstring& headers, std::string payload) {
    auto state = std::make_shared<Exchange>();
    auto& encoded = state->payload;
    encoded = std::move(payload);
    const auto size = static_cast<DWORD>(encoded.size());
    const auto context = Exchange::bind(request, state);
    budget.check();
    state->complete(budget, WinHttpSendRequest(request, headers.c_str(), static_cast<DWORD>(-1),
                                              encoded.data(), size, size, context));
    state->complete(budget, WinHttpReceiveResponse(request, nullptr));
    return response(request, *state, budget);
}

static Json post(const MasterRequest& budget, std::string_view url, std::string_view credentials, std::string_view operation,
                           const Json& fields = Json::object()) {
    budget.check();
    if (url.size() > 512 || !url.starts_with("https://") || !std::ranges::all_of(url, [](unsigned char ch) {
            return ch > 32 && ch < 127 && ch != '\\' && ch != '"';
        })) throw std::invalid_argument("Online service must use a configured HTTPS address.");

    const std::wstring address(url.begin(), url.end());
    URL_COMPONENTS parts{};
    parts.dwStructSize = sizeof(parts);
    parts.dwHostNameLength = parts.dwUrlPathLength = parts.dwExtraInfoLength = static_cast<DWORD>(-1);
    parts.dwUserNameLength = parts.dwPasswordLength = static_cast<DWORD>(-1);
    if (!WinHttpCrackUrl(address.c_str(), 0, 0, &parts) || parts.nScheme != INTERNET_SCHEME_HTTPS
        || !parts.dwHostNameLength || parts.dwUserNameLength || parts.dwPasswordLength || parts.dwExtraInfoLength
        || (parts.dwUrlPathLength && std::wstring_view(parts.lpszUrlPath, parts.dwUrlPathLength) != L"/")) {
        throw std::invalid_argument("Online service address must be an HTTPS origin.");
    }

    const Internet session(WinHttpOpen(L"Vector Multiplayer/0.2", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                      WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, WINHTTP_FLAG_ASYNC));
    if (!session || !WinHttpSetTimeouts(session.get(), 3000, 3000, 3000, 5000)) {
        throw network_error("Could not initialize the online service client");
    }
    const std::wstring host(parts.lpszHostName, parts.dwHostNameLength);
    const Internet connection(WinHttpConnect(session.get(), host.c_str(), parts.nPort, 0));
    if (!connection) throw network_error("Could not connect to the online service");
    const std::wstring route(operation.begin(), operation.end());
    const Internet request(WinHttpOpenRequest(connection.get(), L"POST", route.c_str(), nullptr,
        WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE));
    DWORD redirect = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
    DWORD features = WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_AUTHENTICATION;
    auto body = Json{{"api", online_api}, {"protocol", protocol_version},
                     {"build", online_build}, {"resources", online_resources}};
    body.update(fields);
    std::wstring headers = L"Content-Type: application/json";
    if (credentials.starts_with("Bearer ") && valid_secret(credentials.substr(7))) {
        headers += L"\r\nAuthorization: ";
        headers.append(credentials.begin(), credentials.end());
    } else if (valid_secret(credentials)) {
        body["invite"] = credentials;
    } else if (!credentials.empty() || !operation.starts_with("/v3/discord/")) {
        throw std::invalid_argument("Invalid Online credentials.");
    }
    if (!request || !WinHttpSetOption(request.get(), WINHTTP_OPTION_REDIRECT_POLICY, &redirect, sizeof(redirect))
        || !WinHttpSetOption(request.get(), WINHTTP_OPTION_DISABLE_FEATURE, &features, sizeof(features)))
        throw network_error("Could not configure the online request");
    try {
        return master_exchange(budget, request.get(), headers, body.dump());
    } catch (const OnlineRequestError& error) {
        if (operation == "/v3/discord/start" && error.http_status() == 404)
            throw OnlineRequestError("Discord login is unavailable on this master", "discord_unavailable", false);
        throw;
    }
}

DiscordStart begin_discord(std::string_view url, std::string_view callback) {
    auto response = post({}, url, {}, "/v3/discord/start", {{"callback", callback}});
    auto device = response.value("device", std::string{});
    auto browser = response.value("url", std::string{});
    auto prefix = std::string(url);
    if (prefix.ends_with('/')) prefix.pop_back();
    prefix += "/v3/discord/login?request=";
    if (!valid_secret(device) || !browser.starts_with(prefix) || !valid_secret(std::string_view(browser).substr(prefix.size())))
        throw std::runtime_error("Invalid Discord browser response.");
    return {std::move(device), std::move(browser)};
}

DiscordAuthorization poll_discord(std::string_view url, std::string_view device, std::string_view code, bool remember) {
    const auto reply = post({}, url, {}, "/v3/discord/poll", {{"device", device}, {"code", code}, {"remember", remember}});
    const auto status = reply.value("status", "");
    if (status == "pending") return {};
    if (status == "device_store_full")
        throw OnlineRequestError("Saved device limit reached. Contact the server operator", "device_store_full", false);
    if (status == "authorized") {
        auto session = reply.value("session", std::string{});
        std::string token;
        if (remember && reply.contains("remembered") && !reply.at("remembered").is_null())
            token = reply.at("remembered").get<std::string>();
        if (valid_secret(session) && (token.empty() || valid_secret(token))) return {"Bearer " + session, token};
    }
    throw OnlineRequestError("Discord sign-in expired or was cancelled", "discord_expired", false);
}

std::string resume_discord(std::string_view url, std::string_view remembered) {
    if (!valid_secret(remembered)) throw std::invalid_argument("Invalid device key");
    const auto reply = post({}, url, "Bearer " + std::string(remembered), "/v3/discord/resume");
    const auto status = reply.value("status", "");
    if (status == "expired") return {};
    if (status == "authorized") {
        const auto session = reply.value("session", std::string{});
        if (valid_secret(session)) return "Bearer " + session;
    }
    throw OnlineRequestError("Could not resume saved sign-in", "discord_unavailable", false);
}

void forget_discord(std::string_view url, std::string_view remembered) {
    if (!valid_secret(remembered)) throw std::invalid_argument("Invalid device key");
    const auto reply = post({}, url, "Bearer " + std::string(remembered), "/v3/discord/forget");
    if (reply.value("status", "") != "forgotten")
        throw OnlineRequestError("Could not revoke saved sign-in", "discord_unavailable", false);
}

void end_discord(std::string_view url, std::string_view device, std::string_view session) {
    if (session.empty()) post({}, url, {}, "/v3/discord/cancel", {{"device", device}});
    else post({}, url, session, "/v3/discord/logout");
}

Json request_online_directory(const MasterRequest& request, std::string_view url, std::string_view invite) {
    auto reply = post(request, url, invite, "/v3/directory");
    const auto nodes = reply.find("nodes");
    if (nodes == reply.end() || !nodes->is_array() || nodes->size() > 16)
        throw std::runtime_error("Invalid online server directory.");
    auto entries = Json::array();
    for (auto& node : *nodes) {
        if (!node.is_object()) continue;
        const auto id = node.value("id", Json{});
        const auto name = node.value("name", Json{});
        const auto region = node.value("region", Json{});
        const auto mode = node.value("mode", Json{});
        const auto endpoint = node.value("endpoint", Json{});
        const auto capacity = integer(node.value("capacity", Json{}), server_capacity_limit);
        if (!id.is_string() || !valid_online_id(id.get_ref<const std::string&>())
            || node.value("api", Json{}) != online_api || node.value("protocol", Json{}) != protocol_version
            || node.value("build", Json{}) != Json(online_build) || node.value("resources", Json{}) != Json(online_resources)
            || !name.is_string() || name.get_ref<const std::string&>().size() > 80 || !region.is_string() || !mode.is_string()
            || !endpoint.is_string() || endpoint.get_ref<const std::string&>().size() > 260
            || !capacity || !*capacity || !integer(node.value("players", Json{}), *capacity)) continue;
        node.erase("ping_ms");
        entries.push_back(std::move(node));
    }
    struct Probes final : TransportEvents {
        struct Attempt { size_t index; std::chrono::steady_clock::time_point started; bool complete = false; };
        QuicTransport transport{{}, 8};
        Json& nodes;
        std::map<Connection, Attempt> attempts;
        explicit Probes(Json& values) : nodes(values) {}
        void connected(Connection id) override {
            const auto found = attempts.find(id);
            if (found == attempts.end()) return;
            auto& attempt = found->second;
            nodes[attempt.index]["ping_ms"] = std::chrono::duration<double, std::milli>(
                std::chrono::steady_clock::now() - attempt.started).count();
            attempt.complete = true;
            transport.close(id, "Latency probe complete", DisconnectCode::normal);
        }
        void disconnected(Connection id) override {
            if (const auto found = attempts.find(id); found != attempts.end()) found->second.complete = true;
        }
        void message(Connection, std::string_view) override {}
    };
    constexpr std::size_t parallel_probes = 8;
    for (std::size_t start = 0; start < entries.size(); start += parallel_probes) {
        request.check();
        Probes probes(entries);
        for (auto index = start; index < std::min(entries.size(), start + parallel_probes); ++index) {
            request.check();
            try {
                const auto started = std::chrono::steady_clock::now();
                const auto connection = probes.transport.connect(entries[index].at("endpoint").get_ref<const std::string&>());
                probes.attempts.emplace(connection, Probes::Attempt{index, started});
            } catch (const std::exception&) {
                entries[index]["reachable"] = false;
            }
        }
        poll_probes(request, [&] {
            probes.transport.poll(probes);
            return std::ranges::all_of(probes.attempts, [](const auto& value) { return value.second.complete; });
        });
    }
    request.check();
    reply["nodes"] = std::move(entries);
    return reply;
}

Json request_online_lobbies(const MasterRequest& request, std::string_view url, std::string_view invite, unsigned page) {
    auto result = post(request, url, invite, "/v3/lobbies", {{"page", page}});
    const auto entries = result.find("lobbies");
    const auto current = integer(result.value("page", Json{}), server_capacity_limit - 1);
    const auto pages = integer(result.value("pages", Json{}), server_capacity_limit);
    if (entries == result.end() || !entries->is_array() || entries->size() > 16 || !current || !pages || *current >= *pages)
        throw std::runtime_error("Invalid online lobby directory.");
    return result;
}

OnlineGrant request_online_grant(const MasterRequest& request, std::string_view url, std::string_view invite, std::string_view node,
                                 std::string_view instance, std::string_view assignment) {
    if (!valid_online_id(node)) throw std::invalid_argument("Select an online server.");
    Json query{{"node", node}};
    if (!instance.empty()) query["instance"] = instance;
    if (!assignment.empty()) query["assignment"] = assignment;
    const auto document = post(request, url, invite, "/v3/join", query);
    const auto* reply = &document;
    if (reply->value("node", std::string{}) != node) throw std::runtime_error("Online service changed the selected server.");
    const auto endpoint = reply->value("endpoint", std::string{});
    const auto ticket = reply->value("ticket", std::string{});
    if (endpoint.empty() || endpoint.size() > 260 || ticket.empty() || ticket.size() > max_ticket_length) {
        throw std::runtime_error("Incomplete online service response.");
    }
    return {endpoint, ticket};
}

Json resolve_online_lobby(const MasterRequest& request, std::string_view url, std::string_view invite, std::string_view code) {
    return resolve_with_retry(request, [&] {
        return post(request, url, invite, "/v3/lobby/resolve", {{"code", code}});
    });
}

Json request_match_queue(const MasterRequest& request, std::string_view url, std::string_view invite, const Json& query) {
    return post(request, url, invite, "/v3/queue", query);
}

}