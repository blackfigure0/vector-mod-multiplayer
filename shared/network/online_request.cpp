#include "online_request.hpp"

#include <algorithm>
#include <tuple>

#include <utility>

namespace multiplayer {

namespace {

constexpr unsigned maximum_attempts = 5;
constexpr double retry_window_seconds = 30.;
constexpr std::size_t maximum_candidate_nodes = 3;

std::string diagnostic_message(std::string message, std::string_view reason, unsigned http_status, unsigned windows_error) {
    message += " (";
    if (http_status) message += "HTTP " + std::to_string(http_status) + "; ";
    else if (windows_error) message += "Windows " + std::to_string(windows_error) + "; ";
    message += reason;
    return message + ").";
}

}

OnlineRequestError::OnlineRequestError(std::string message, std::string reason, bool retryable,
                                     unsigned http_status, unsigned windows_error)
    : std::runtime_error(diagnostic_message(std::move(message), reason, http_status, windows_error)),
      reason_(std::move(reason)), retryable_(retryable), http_status_(http_status), windows_error_(windows_error) {}

Json OnlineRequestError::status(bool terminal, unsigned attempt, unsigned retry_seconds) const {
    auto text = std::string(what());
    if (!terminal) text += " Retrying in " + std::to_string(retry_seconds) + " seconds...";
    else if (retryable_) text += " Connection attempts stopped. Please try again.";
    return {{"type", "bridge_status"}, {"text", text}, {"reason", reason_}, {"http_status", http_status_},
            {"windows_error", windows_error_}, {"retryable", retryable_}, {"terminal", terminal},
            {"attempt", attempt}, {"retry_seconds", retry_seconds}};
}

bool OnlineRequestError::try_other_node() const noexcept {
    return reason_ == "room_full" || reason_ == "room_closed" || reason_ == "node_unavailable"
        || reason_ == "node_not_found" || reason_ == "transport_timeout" || reason_ == "quic_connection_error";
}

OnlineRequestError online_disconnect_error(DisconnectCode cause, std::string_view reason, OnlineConnectionContext context) {
    const auto error = [&](const char* code, bool retryable) {
        return OnlineRequestError(std::string(reason), code, retryable);
    };
    switch (cause) {
    case DisconnectCode::capacity: return error("room_full", true);
    case DisconnectCode::duplicate_identity: return error("identity_connected", true);
    case DisconnectCode::closed: return error("room_closed", true);
    case DisconnectCode::banned: return error("online_banned", false);
    case DisconnectCode::moderation: return error("moderation", false);
    case DisconnectCode::protocol: return error("incompatible", false);
    case DisconnectCode::admission: return error("admission_rejected", context == OnlineConnectionContext::recovering);
    case DisconnectCode::transport:
    case DisconnectCode::delivery:
    case DisconnectCode::normal: return error("quic_connection_error", true);
    default: return error("quic_connection_error", false);
    }
}

bool available_online_node(const Json& node) {
    if (!node.is_object()) return false;
    const auto id = node.value("id", Json{});
    const auto ping = number(node.value("ping_ms", Json{}));
    const auto count = integer(node.value("players", Json{}), server_capacity_limit);
    const auto capacity = integer(node.value("capacity", Json{}), server_capacity_limit);
    return id.is_string() && !id.get_ref<const std::string&>().empty()
        && ping && *ping >= 0 && *ping <= 2000 && count && capacity && *count < *capacity;
}

std::vector<std::string> online_candidates(const Json& nodes, std::string_view preferred) {
    std::vector<std::tuple<bool, double, std::string>> ranked;
    if (!nodes.is_array()) return {};
    for (const auto& node : nodes) {
        if (!available_online_node(node)) continue;
        auto id = node.at("id").get<std::string>();
        ranked.emplace_back(id != preferred, node.at("ping_ms").get<double>(), std::move(id));
    }
    std::ranges::sort(ranked);
    std::vector<std::string> selected;
    for (auto& [is_alternative, ping, id] : ranked) {
        if (std::ranges::find(selected, id) != selected.end()) continue;
        selected.push_back(std::move(id));
        if (selected.size() == maximum_candidate_nodes) break;
    }
    return selected;
}

Json decode_master_response(unsigned status, std::string_view body) {
    const auto document = parse_json(body, 24576);
    if (status == 200) {
        if (!document || !document->is_object())
            throw OnlineRequestError("Malformed online service response", "invalid_response", false, status);
        return *document;
    }
    std::string_view reason = "http_error";
    std::string_view message = "Online service request failed";
    const bool retryable = status == 408 || status == 429 || status == 500 || status == 502 || status == 503 || status == 504;
    if (status == 401 || status == 403) {
        reason = "invitation_rejected";
        message = "Invitation rejected";
    } else if (status == 409 || status == 410) {
        reason = "incompatible_version";
        message = "Update Vector Multiplayer to connect";
    } else if (status == 429) {
        reason = "rate_limited";
        message = "Too many attempts";
    } else if (retryable) {
        reason = "service_unavailable";
        message = "Online service is temporarily unavailable";
    }
    const auto code = document && document->is_object() ? document->value("code", Json{}) : Json{};
    if (code.is_string()) {
        if (status == 401 && code == "session_expired") {
            reason = "session_expired";
            message = "Online session expired. Sign in again";
        } else if (status == 403 && code == "online_banned") {
            reason = "online_banned";
            message = "Online access banned";
        } else if (status == 503 && code == "room_full") {
            reason = "room_full";
            message = "Selected online room is full";
        } else if (status == 503 && code == "node_unavailable") {
            reason = "node_unavailable";
            message = "Selected online server is temporarily unavailable";
        } else if (status == 503 && code == "room_closed") {
            reason = "room_closed";
            message = "Selected online room is not accepting players";
        } else if (status == 404 && code == "node_not_found") {
            reason = "node_not_found";
            message = "Selected online server no longer exists";
        } else if (status == 404 && code == "lobby_code_not_found") {
            reason = "lobby_code_not_found";
            message = "Lobby code is invalid or expired";
        }
    }
    throw OnlineRequestError(std::string(message), std::string(reason), retryable, status);
}

void OnlineRequestAttempts::reset(double now) noexcept {
    attempt_ = 0;
    deadline_ = now + retry_window_seconds;
}

std::optional<unsigned> OnlineRequestAttempts::retry(const OnlineRequestError& error, double now) const noexcept {
    if (!error.retryable() || !attempt_ || attempt_ >= maximum_attempts) return {};
    const auto delay = 1u << (attempt_ - 1);
    if (now + delay >= deadline_) return {};
    return delay;
}

}