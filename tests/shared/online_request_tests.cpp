#include "network/online_request.hpp"
#include "gameplay/match_prompt.hpp"
#include "../test.hpp"

using namespace multiplayer;

namespace {

void failures_preserve_status_without_exposing_response_content() {
    for (const auto status : {400u, 401u, 403u, 404u, 409u, 410u, 429u, 500u, 502u, 503u, 504u}) {
        try {
            decode_master_response(status, R"({"message":"secret invitation token","code":"secret invitation token"})");
            CHECK(false);
        } catch (const OnlineRequestError& error) {
            const auto report = error.status(true, 1);
            CHECK(report.at("http_status") == status);
            CHECK(std::string(error.what()).find(std::to_string(status)) != std::string::npos);
            CHECK(report.dump().find("secret") == std::string::npos);
            CHECK(!error.lobby_code_not_found());
            CHECK(error.retryable() == (status == 429 || status >= 500));
        }
    }
    for (const auto reason : {"room_full", "node_unavailable", "room_closed"}) {
        try {
            decode_master_response(503, Json{{"code", reason}}.dump());
            CHECK(false);
        } catch (const OnlineRequestError& error) {
            CHECK(error.status(true, 1).at("reason") == reason);
        }
    }
    CHECK(decode_master_response(200, R"({"nodes":[]})").at("nodes").empty());
    try { decode_master_response(404, R"({"code":"lobby_code_not_found"})"); CHECK(false); }
    catch (const OnlineRequestError& error) { CHECK(error.lobby_code_not_found() && !error.retryable()); }
    try { decode_master_response(403, R"({"code":"online_banned"})"); CHECK(false); }
    catch (const OnlineRequestError& error) {
        CHECK(error.moderation() && !error.retryable() && error.status(true, 1).at("reason") == "online_banned");
    }
    try { decode_master_response(503, "<html>secret</html>"); CHECK(false); }
    catch (const OnlineRequestError& error) { CHECK(error.status(true, 1).at("reason") == "service_unavailable"); }
    try { decode_master_response(200, "[]"); CHECK(false); }
    catch (const OnlineRequestError& error) { CHECK(!error.retryable()); }
}

void retry_budget_stops_permanent_errors_and_exhaustion() {
    const OnlineRequestError temporary("Unavailable", "service_unavailable", true, 503);
    const OnlineRequestError permanent("Rejected", "invitation_rejected", false, 403);
    OnlineRequestAttempts attempts;
    attempts.reset(0.);
    double now = 0.;
    for (const auto delay : {1u, 2u, 4u, 8u}) {
        attempts.begin();
        CHECK(!attempts.retry(permanent, now));
        CHECK(attempts.retry(temporary, now) == delay);
        CHECK(temporary.status(false, attempts.count(), delay).at("retry_seconds") == delay);
        now += delay;
    }
    attempts.begin();
    CHECK(!attempts.retry(temporary, now));
    attempts.reset(10.);
    attempts.begin();
    CHECK(!attempts.retry(temporary, 39.));
    CHECK(attempts.retry(temporary, 11.) == 1);
}

void selection_prefers_reachable_capacity_and_keeps_bounded_alternatives() {
    const auto nodes = Json::parse(R"([
        {"id":"slow","ping_ms":150,"players":2,"capacity":8},
        {"id":"unreachable","players":0,"capacity":8},
        {"id":"full","ping_ms":1,"players":50,"capacity":50},
        {"id":"beta","ping_ms":10,"players":49,"capacity":50},
        {"id":"alpha","ping_ms":10,"players":0,"capacity":8},
        {"id":"spare","ping_ms":30,"players":0,"capacity":8},
        {"id":"invalid","ping_ms":-1,"players":0,"capacity":8}
    ])");
    CHECK(online_candidates(nodes, {}) == std::vector<std::string>({"alpha", "beta", "spare"}));
    CHECK(online_candidates(nodes, "slow") == std::vector<std::string>({"slow", "alpha", "beta"}));
    CHECK(online_candidates(nodes, "full") == online_candidates(nodes, "unreachable"));
    CHECK(!available_online_node(nodes[1]) && !available_online_node(nodes[2]));
    CHECK(online_candidates(Json::array({nodes[1], nodes[2]}), {}).empty());
}

void fallback_is_reserved_for_node_failures() {
    for (const auto reason : {"room_full", "room_closed", "node_unavailable", "node_not_found",
                              "transport_timeout", "quic_connection_error"}) {
        CHECK(OnlineRequestError("Failed", reason, true).try_other_node());
    }
    for (const auto reason : {"https_error", "invitation_rejected", "incompatible_version", "rate_limited"}) {
        CHECK(!OnlineRequestError("Failed", reason, false).try_other_node());
    }
}

void match_offer_keys_require_a_fresh_focused_press_on_the_current_offer() {
    MatchOfferKeys keys;
    CHECK(keys.update("old", true, true, false, 1) == MatchAnswer::none);
    CHECK(keys.update("old", true, true, false, 1) == MatchAnswer::none);
    CHECK(keys.update("old", true, false, false, 1) == MatchAnswer::none);
    CHECK(keys.update("old", true, true, false, 1) == MatchAnswer::accept);
    CHECK(keys.update("fresh", true, true, false, 1) == MatchAnswer::none);
    CHECK(keys.update("fresh", false, false, false, 2) == MatchAnswer::none);
    CHECK(keys.update("fresh", true, false, true, 2) == MatchAnswer::none);
    CHECK(keys.update("fresh", true, false, false, 2) == MatchAnswer::none);
    CHECK(keys.update("fresh", true, true, false, 3) == MatchAnswer::none);
    CHECK(keys.update("fresh", true, false, false, 3) == MatchAnswer::none);
    CHECK(keys.update("fresh", true, true, true, 3) == MatchAnswer::none);
    CHECK(keys.update("fresh", true, false, false, 3) == MatchAnswer::none);
    CHECK(keys.update("fresh", true, false, true, 3) == MatchAnswer::decline);
}

}

void retry_policy_distinguishes_transport_loss_from_server_rejection() {
    const auto stopped = online_disconnect_error(DisconnectCode::normal, "Changed diagnostic");
    const auto lost = online_disconnect_error(DisconnectCode::transport, "Changed diagnostic");
    const auto still_connected = online_disconnect_error(DisconnectCode::duplicate_identity, "Changed diagnostic");
    OnlineRequestAttempts attempts;
    attempts.reset(10.);
    attempts.begin();
    for (const auto& [code, reason] : {std::pair{DisconnectCode::capacity, "room_full"},
                                      std::pair{DisconnectCode::closed, "room_closed"},
                                      std::pair{DisconnectCode::delivery, "quic_connection_error"}}) {
        const auto failure = online_disconnect_error(code, "Online access banned.");
        CHECK(failure.retryable() && !failure.moderation() && failure.status(true, 1).at("reason") == reason);
    }
    CHECK(attempts.retry(stopped, 10.) == 1);
    CHECK(attempts.retry(lost, 10.) == 1);
    CHECK(attempts.retry(still_connected, 10.) == 1);
    CHECK(!attempts.retry(stopped, 39.));
    CHECK(!attempts.retry(online_disconnect_error(DisconnectCode::moderation, "Changed diagnostic"), 10.));
    CHECK(online_disconnect_error(DisconnectCode::banned, "Changed diagnostic").moderation());
    CHECK(!attempts.retry(online_disconnect_error(DisconnectCode::banned, "Changed diagnostic"), 10.));
    CHECK(!attempts.retry(online_disconnect_error(DisconnectCode::admission, "Changed diagnostic"), 10.));
    CHECK(!attempts.retry(online_disconnect_error(DisconnectCode::protocol, "Changed diagnostic"), 10.));
}

void recovery_admission_retries_within_the_original_attempt_and_time_limits() {
    const auto initial = online_disconnect_error(DisconnectCode::admission, "Changed diagnostic", OnlineConnectionContext::connecting);
    const auto recovery = online_disconnect_error(DisconnectCode::admission, "Changed diagnostic", OnlineConnectionContext::recovering);
    CHECK(!initial.retryable());
    CHECK(recovery.retryable());
    CHECK(recovery.status(false, 1, 1).at("reason") == "admission_rejected");
    CHECK(!recovery.try_other_node());
    OnlineRequestAttempts attempts;
    attempts.reset(0.);
    double now = 0.;
    for (const auto delay : {1u, 2u, 4u, 8u}) {
        attempts.begin();
        CHECK(!attempts.retry(initial, now));
        CHECK(attempts.retry(recovery, now) == delay);
        now += delay;
    }
    attempts.begin();
    CHECK(!attempts.retry(recovery, now));
    attempts.reset(10.);
    attempts.begin();
    CHECK(!attempts.retry(recovery, 39.));
    for (const auto code : {DisconnectCode::moderation, DisconnectCode::banned, DisconnectCode::protocol,
                            DisconnectCode::unknown}) {
        const auto rejected = online_disconnect_error(code, "Online connection closed normally.", OnlineConnectionContext::recovering);
        CHECK(!rejected.retryable());
        CHECK(!attempts.retry(rejected, 11.));
    }
}

int main() { return run_tests({recovery_admission_retries_within_the_original_attempt_and_time_limits,
                             retry_policy_distinguishes_transport_loss_from_server_rejection,
                             failures_preserve_status_without_exposing_response_content,
                             retry_budget_stops_permanent_errors_and_exhaustion,
                             selection_prefers_reachable_capacity_and_keeps_bounded_alternatives,
                             fallback_is_reserved_for_node_failures,
                             match_offer_keys_require_a_fresh_focused_press_on_the_current_offer}); }