#include "online.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <stdexcept>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <bcrypt.h>
#else
#include <openssl/evp.h>
#include <openssl/hmac.h>
#endif
#include "network/resource_hash.hpp"

namespace multiplayer {
namespace {

constexpr std::string_view hex = "0123456789abcdef";
constexpr size_t replay_cache_limit = 4096;

bool fixed_equal(std::string_view left, std::string_view right) noexcept {
    if (left.size() != right.size()) return false;
    uint8_t difference = 0;
    for (size_t index = 0; index < left.size(); ++index) {
        difference |= static_cast<uint8_t>(left[index] ^ right[index]);
    }
    return difference == 0;
}

bool hexadecimal(std::string_view value, size_t size) noexcept {
    return value.size() == size && std::ranges::all_of(value, [](char ch) { return hex.find(ch) != hex.npos; });
}

}

std::optional<NodeKey> parse_node_key(std::string_view text) noexcept {
    if (!hexadecimal(text, 64)) return {};
    NodeKey key{};
    for (size_t index = 0; index < key.size(); ++index) {
        key[index] = static_cast<uint8_t>((hex.find(text[index * 2]) << 4) | hex.find(text[index * 2 + 1]));
    }
    return key;
}

std::string authenticate(std::span<const uint8_t> key, std::string_view text) {
    std::array<uint8_t, 32> result{};
#ifdef _WIN32
    BCRYPT_ALG_HANDLE algorithm{};
    if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, BCRYPT_ALG_HANDLE_HMAC_FLAG) < 0) {
        throw std::runtime_error("Cannot initialize ticket verifier");
    }
    const auto status = BCryptHash(algorithm, const_cast<PUCHAR>(key.data()), static_cast<ULONG>(key.size()),
        const_cast<PUCHAR>(reinterpret_cast<const UCHAR*>(text.data())), static_cast<ULONG>(text.size()),
        result.data(), static_cast<ULONG>(result.size()));
    BCryptCloseAlgorithmProvider(algorithm, 0);
    if (status < 0) throw std::runtime_error("Cannot verify ticket");
#else
    unsigned length{};
    if (!HMAC(EVP_sha256(), key.data(), static_cast<int>(key.size()),
              reinterpret_cast<const unsigned char*>(text.data()), text.size(), result.data(), &length)
        || length != result.size()) throw std::runtime_error("Cannot verify ticket");
#endif
    return hex_bytes(result);
}

std::optional<std::string> open_admission_player(const Json& hello) {
    const auto text = [&](const char* key) {
        const auto found = hello.find(key);
        return found != hello.end() && found->is_string() ? std::string_view(found->get_ref<const std::string&>())
                                                          : std::string_view{};
    };
    const auto player = hello.value("player", Json{});
    if (hello.contains("ticket") || !player.is_string() || !hexadecimal(player.get_ref<const std::string&>(), 32)
        || integer(hello.value("protocol", Json{}), UINT32_MAX) != protocol_version
        || text("build") != online_build || text("resources") != online_resources) return {};
    return "local-" + player.get<std::string>();
}

std::optional<TicketIdentity> TicketVerifier::consume(std::string_view ticket, uint64_t unix_time) {
    if (ticket.size() > max_ticket_length) return {};
    std::array<std::string_view, 11> fields;
    auto rest = ticket;
    for (auto& value : std::span(fields).first(fields.size() - 1)) {
        const auto split = rest.find('.');
        if (split == rest.npos) return {};
        value = rest.substr(0, split);
        rest.remove_prefix(split + 1);
    }
    fields.back() = rest;
    const auto& [version, node, room, protocol, build, resources, player, expires, instance, nonce, tail] = fields;
    const auto separator = tail.find('.');
    const auto signature = separator == tail.npos ? tail : tail.substr(separator + 1);
    uint64_t expiry{};
    const auto end = expires.data() + expires.size();
    if (version != "v3" || node != node_.node || room != node_.room || protocol != std::to_string(protocol_version)
        || build != online_build || resources != online_resources
        || instance != node_.instance || !hexadecimal(instance, 32) || !valid_online_id(player)
        || !hexadecimal(nonce, 32) || !hexadecimal(signature, 64) || expires.empty()) return {};
    const auto parsed = std::from_chars(expires.data(), end, expiry);
    if (parsed.ec != std::errc{} || parsed.ptr != end || expiry <= unix_time || expiry - unix_time > ticket_ttl_seconds + 5) {
        return {};
    }
    if (!fixed_equal(signature, authenticate(node_.key, ticket.substr(0, ticket.size() - signature.size() - 1)))) {
        return {};
    }
    TicketIdentity identity{std::string(player), {}};
    if (separator != tail.npos) {
        const auto encoded = tail.substr(0, separator);
        if (encoded.empty() || encoded.size() > 144 || encoded.size() % 2 != 0
            || !hexadecimal(encoded, encoded.size())) return {};
        std::string decoded;
        for (size_t i = 0; i < encoded.size(); i += 2)
            decoded.push_back(static_cast<char>(hex.find(encoded[i]) * 16 + hex.find(encoded[i + 1])));
        identity.nickname = nickname(decoded).value_or("");
    }
    std::erase_if(used_, [&](const auto& entry) { return entry.second <= unix_time; });
    if (used_.size() >= replay_cache_limit || !used_.emplace(std::string(nonce), expiry).second) return {};
    return identity;
}

OnlineServer::OnlineServer(Transport& transport, OnlineNode node)
    : transport_(transport), tickets_(std::move(node)),
      gameplay_(transport, tickets_.node().capacity, tickets_.node().instance) {}

bool OnlineServer::Budget::take(double now, double rate, double burst, double count) noexcept {
    tokens = last ? std::min(burst, tokens + std::max(0., now - *last) * rate) : burst;
    last = now;
    if (tokens < count) return false;
    tokens -= count;
    return true;
}

void OnlineServer::connected(Connection connection) {
    if (!accepting_) {
        transport_.close(connection, "Room admission closed", DisconnectCode::closed);
        return;
    }
    if (gameplay_.player_count() >= tickets_.node().capacity) {
        transport_.close(connection, "Room full", DisconnectCode::capacity);
        return;
    }
    peers_.try_emplace(connection, Peer{now_ + 4., {}, {}, {}, {}, {}, 0});
}

void OnlineServer::disconnected(Connection connection) {
    peers_.erase(connection);
    gameplay_.disconnected(connection, now_);
}

void OnlineServer::disconnected(Connection connection, std::string_view, DisconnectOrigin origin) {
    const auto peer = peers_.find(connection);
    if (departure_penalties_enabled_ && origin != DisconnectOrigin::service && peer != peers_.end()
        && gameplay_.abandonable_series(connection, now_))
        record_departure(peer->second.player);
    disconnected(connection);
}

void OnlineServer::reject(Connection connection, const char* reason, DisconnectCode code) {
    disconnected(connection);
    transport_.close(connection, reason, code);
}

OnlineServer::Admission OnlineServer::authorize(Connection connection, Peer& peer, std::string_view bytes) {
    if (!accepting_) return Admission::closed;
    if (gameplay_.player_count() >= tickets_.node().capacity) return Admission::full;
    if (bytes.size() > 1024 || !bytes.starts_with('J') || !peer.auth.take(now_, 1, 1)) return Admission::rejected;
    const auto request = read_control(bytes);
    if (!request || request->value("type", Json{}) != "online_hello") return Admission::rejected;
    const auto ticket = request->find("ticket");
    const auto outfit = integer(request->value("a", Json{}), 255);
    if (!outfit || !valid_appearance(*outfit)) return Admission::rejected;
    std::optional<std::string> player;
    std::string verified_name;
    if (tickets_.node().admission == NodeAdmission::open) {
        player = open_admission_player(*request);
    } else if (ticket != request->end() && ticket->is_string()) {
        auto identity = tickets_.consume(ticket->get_ref<const std::string&>(), unix_time_);
        if (!identity) return Admission::rejected;
        player = std::move(identity->player);
        verified_name = std::move(identity->nickname);
    }
    if (!player) return Admission::rejected;
    if (banned_.contains(*player)) return Admission::banned;
    if (std::ranges::any_of(peers_, [&](const auto& entry) { return entry.second.player == *player; }))
        return Admission::duplicate_identity;
    if (gameplay_.player_count() + held_for_others(*player) >= tickets_.node().capacity) return Admission::full;
    if (!transport_.admit(connection)) return Admission::full;
    const auto admission = gameplay_.join(connection, *player, *outfit, std::move(verified_name));
    if (admission == SessionAdmission::duplicate_identity) return Admission::duplicate_identity;
    if (admission != SessionAdmission::accepted) return Admission::rejected;
    peer.player = std::move(*player);
    return Admission::accepted;
}

void OnlineServer::message(Connection connection, std::string_view bytes) {
    const auto it = peers_.find(connection);
    if (it == peers_.end() || bytes.empty()) return;
    auto& peer = it->second;
    if (peer.player.empty()) {
        switch (authorize(connection, peer, bytes)) {
        case Admission::accepted: break;
        case Admission::rejected: reject(connection, "Invalid or expired invitation ticket", DisconnectCode::admission); break;
        case Admission::banned: reject(connection, "Online player banned", DisconnectCode::banned); break;
        case Admission::duplicate_identity: reject(connection, "Online identity is already connected", DisconnectCode::duplicate_identity); break;
        case Admission::full: reject(connection, "Room full", DisconnectCode::capacity); break;
        case Admission::closed: reject(connection, "Room admission closed", DisconnectCode::closed); break;
        }
        return;
    }
    auto* session = gameplay_.session(connection);
    if (!session) return;
    const bool is_control = bytes.starts_with('J');
    if (!peer.bytes.take(now_, 65536, 49152, static_cast<double>(bytes.size()))
        || (is_control && !peer.control.take(now_, 20, 20))
        || (!is_control && !peer.poses.take(now_, 70, 40))) {
        if (is_control) reject(connection, "Control message budget exhausted", DisconnectCode::protocol);
        return;
    }
    bool allowed = true;
    std::optional<std::uint32_t> series;
    const auto datagram = read_activity_datagram(bytes);
    if (datagram && datagram->payload.starts_with("VHS1") && read_hunter_sample(datagram->payload)) {
        static_cast<void>(gameplay_.receive(connection, bytes, now_));
        return;
    }
    if (is_control) {
        const auto message = read_control(bytes);
        const auto type = message ? message->value("type", Json{}) : Json{};
        if (departure_penalties_enabled_ && (type == "state" || type == "activity_leave" || type == "free_roam"
            || (type == "one_life_event" && message->value("kind", Json{}) == "left")))
            series = gameplay_.abandonable_series(connection, now_);
        if (type == "one_life_event") {
            const auto kind = message->value("kind", Json{});
            if (kind == "sprint") return;
            if ((kind == "shoot" || kind == "ability_cancel" || kind == "ability_done" || kind == "shot_fire")
                && integer(message->value("round", Json{}), UINT32_MAX)
                && number(message->value("occurred_at", Json{}))) {
                static_cast<void>(gameplay_.receive(connection, bytes, now_));
                return;
            }
        }
        allowed = type == "state" || type == "level_loaded" || type == "time_ping"
#ifdef MULTIPLAYER_SIMULATION
            || type == "simulation_begin" || type == "simulation_ready"
#endif
            || type == "one_life_event" || type == "hunter_ack" || type == "activity_leave" || type == "free_roam"
            || type == "post_match" || type == "series_sample"
            || (type.is_string() && lobby_request(type.get_ref<const std::string&>()));
    }
    const auto accepted = allowed && gameplay_.receive(connection, bytes, now_);
    if (series && gameplay_.left_series(connection, *series)) record_departure(peer.player);
    const auto failures = gameplay_.delivery_failures();
    if (!failures.empty()) {
        for (const auto failed : failures) reject(failed, "Reliable session control delivery failed", DisconnectCode::delivery);
        return;
    }
    if (!accepted && ++peer.invalid >= 12) {
        reject(connection, "Too many invalid game messages", DisconnectCode::protocol);
    }
}

void OnlineServer::set_time(double now, uint64_t unix_time) noexcept {
    now_ = now;
    unix_time_ = unix_time;
}

void OnlineServer::tick(double now, uint64_t unix_time) {
    set_time(now, unix_time);
    for (auto it = peers_.begin(); it != peers_.end();) {
        const auto current = it++;
        if (current->second.player.empty() && now >= current->second.deadline) {
            reject(current->first, "Invitation timed out", DisconnectCode::admission);
        }
    }
    gameplay_.tick(now);
    start_reserved_match();
    for (const auto failed : gameplay_.delivery_failures()) reject(failed, "Reliable session control delivery failed", DisconnectCode::delivery);
}

Connection OnlineServer::player_connection(std::string_view player) const {
    if (player.empty()) return {};
    const auto found = std::ranges::find_if(peers_, [player](const auto& entry) { return entry.second.player == player; });
    return found == peers_.end() ? Connection{} : found->first;
}

std::size_t OnlineServer::held_for_others(std::string_view player) const {
    if (!reservation_ || reservation_->state != SeatState::held || unix_time_ >= reservation_->expires) return 0;
    return static_cast<std::size_t>(std::ranges::count_if(reservation_->players, [&](const auto& reserved) {
        return reserved != player && !player_connection(reserved);
    }));
}

Json OnlineServer::active_players() const {
    auto result = Json::array();
    for (const auto& [connection, peer] : peers_) {
        if (!peer.player.empty()) {
            Json presence{{"player", peer.player}, {"eligible", gameplay_.public_match_eligible(connection)
                && departure_capacity() && !pending_departure(peer.player)}};
            const auto* session = gameplay_.session(connection);
            if (session && session->state) {
                for (const auto& mode : mode_descriptors) {
                    if (mode.client_support && mode.supports_queue() && supports_mode(*session->state, mode.mode)) {
                        if (!presence.contains("modes")) presence["modes"] = Json::array();
                        presence["modes"].push_back(mode.wire_name);
                    }
                }
            }
            result.push_back(std::move(presence));
        }
    }
    return result;
}

Json OnlineServer::reservation_status() const {
    if (!reservation_ || unix_time_ >= reservation_->expires) return {};
    const auto state = reservation_->state == SeatState::held ? "held"
        : reservation_->state == SeatState::started ? "started" : "rejected";
    return {{"id", reservation_->id}, {"state", state}};
}

void OnlineServer::apply_reservation(const Json& command) {
    if (!command.is_object() || command.value("instance", Json{}) != Json(tickets_.node().instance)) {
        reservation_.reset();
        return;
    }
    const auto id = command.value("id", Json{});
    const auto mode = command.value("mode", Json{});
    const auto level = command.value("level", Json{});
    const auto expiry = command.value("expires", Json{});
    const auto players = command.value("players", Json{});
    const auto start = command.value("start", Json{});
    const auto parsed_mode = mode.is_string() ? online_match_mode(mode.get_ref<const std::string&>()) : std::nullopt;
    if (!id.is_string() || id.get_ref<const std::string&>().size() != 32
        || !valid_online_id(id.get_ref<const std::string&>()) || !parsed_mode
        || !level.is_string() || !expiry.is_number_unsigned() || !start.is_boolean()
        || !players.is_array() || !queue_roster_size(*parsed_mode, players.size())
        || players.size() > tickets_.node().capacity) {
        reservation_.reset();
        return;
    }
    const auto kind = *parsed_mode;
    const auto map = level_index(level.get_ref<const std::string&>());
    const auto expires = expiry.get<std::uint64_t>();
    if (!map || !matchmaking_map(*map) || expires <= unix_time_ || expires - unix_time_ > 32) {
        reservation_.reset();
        return;
    }
    std::vector<std::string> roster;
    for (const auto& value : players) {
        if (!value.is_string() || !valid_online_id(value.get_ref<const std::string&>())
            || std::ranges::find(roster, value.get_ref<const std::string&>()) != roster.end()) {
            reservation_.reset();
            return;
        }
        roster.push_back(value.get<std::string>());
    }
    if (reservation_ && reservation_->id == id.get_ref<const std::string&>()) {
        if (reservation_->mode == kind && reservation_->level == *map && reservation_->expires == expires
            && reservation_->players == roster && start == true) {
            reservation_->start = true;
        }
        return;
    }
    reservation_.emplace(Reservation{id.get<std::string>(), kind, *map, expires, std::move(roster), start.get<bool>()});
    if (!accepting_ || !departure_capacity() || (mode_descriptor(kind)->hunter_geometry && !gameplay_.hunter_available())) return;
    std::size_t absent = 0;
    for (const auto& player : reservation_->players) {
        if (banned_.contains(player) || pending_departure(player)) return;
        if (const auto connection = player_connection(player)) {
            const auto* session = gameplay_.session(connection);
            if (!gameplay_.public_match_eligible(connection) || !session || !session->state
                || !supports_mode(*session->state, kind)) return;
        } else ++absent;
    }
    if (gameplay_.player_count() + absent <= tickets_.node().capacity) reservation_->state = SeatState::held;
}

void OnlineServer::start_reserved_match() {
    if (!reservation_ || reservation_->state != SeatState::held || !reservation_->start
        || unix_time_ >= reservation_->expires || !accepting_) return;
    std::vector<Connection> roster;
    for (const auto& player : reservation_->players) {
        const auto connection = player_connection(player);
        if (!connection) return;
        const auto* session = gameplay_.session(connection);
        if (!session || !session->state) return;
        if (!gameplay_.public_match_eligible(connection) || !departure_capacity() || pending_departure(player)
            || !supports_mode(*session->state, reservation_->mode)) {
            reservation_->state = SeatState::rejected;
            return;
        }
        roster.push_back(connection);
    }
    const auto activity = gameplay_.start_match(reservation_->mode, Route::single, reservation_->level, roster, now_, MatchFormat::series);
    reservation_->state = activity ? SeatState::started : SeatState::rejected;
}

void OnlineServer::ban(std::string player) {
    if (!valid_online_id(player)) throw std::invalid_argument("Invalid player identifier");
    const auto [item, inserted] = banned_.insert(std::move(player));
    if (inserted) {
        if (const auto connection = player_connection(*item)) reject(connection, "Online player banned", DisconnectCode::banned);
    }
}

void OnlineServer::replace_bans(std::set<std::string, std::less<>> bans) {
    banned_ = std::move(bans);
    for (const auto& player : banned_) {
        if (const auto connection = player_connection(player)) reject(connection, "Online player banned", DisconnectCode::banned);
    }
}

void OnlineServer::kick(std::string_view player) {
    if (const auto connection = player_connection(player)) reject(connection, "Removed by moderator", DisconnectCode::moderation);
}

bool OnlineServer::disconnect_session(std::string_view player, Connection session) {
    const auto found = peers_.find(session);
    if (found == peers_.end() || found->second.player != player || !gameplay_.session(session)) return false;
    reject(found->first, "Removed by moderator", DisconnectCode::moderation);
    return true;
}

OnlineServer::NoticeDelivery OnlineServer::warn_match_departure(std::string_view player, Connection session,
                                                                std::string_view request) {
    const auto found = peers_.find(session);
    if (found == peers_.end() || found->second.player != player || !gameplay_.session(session))
        return NoticeDelivery::session_gone;
    if (request.size() != 32 || !valid_online_id(request)) return NoticeDelivery::failed;
    const auto notice = control({{"type", "server_notice"}, {"code", "match_departure_warning"}, {"id", request}});
    return transport_.send(session, notice, true) ? NoticeDelivery::sent : NoticeDelivery::failed;
}

void OnlineServer::record_departure(std::string_view player) {
    if (departures_.size() >= maximum_departures) throw std::logic_error("Matchmaking departure capacity exhausted");
    departures_.push_back({random_online_id(), std::string(player), unix_time_});
    departure_changed_ = true;
}

bool OnlineServer::pending_departure(std::string_view player) const {
    return departure_penalties_enabled_ && std::ranges::any_of(departures_, [&](const Departure& departure) {
        return departure.player == player;
    });
}

bool OnlineServer::departure_capacity() const noexcept {
    return departures_.size() <= maximum_departures - tickets_.node().capacity;
}

Json OnlineServer::departure_reports() const {
    auto reports = Json::array();
    for (const auto& entry : departures_)
        reports.push_back({{"id", entry.id}, {"player", entry.player}, {"occurred_at", entry.occurred_at}});
    return reports;
}

void OnlineServer::restore_departures(const Json& reports) {
    if (!reports.is_array() || reports.size() > maximum_departures)
        throw std::invalid_argument("Invalid matchmaking departures in node status");
    std::vector<Departure> restored;
    for (const auto& report : reports) {
        const auto id = report.at("id").get<std::string>();
        const auto player = report.at("player").get<std::string>();
        const auto stamp = report.at("occurred_at");
        if (!hexadecimal(id, 32) || !valid_online_id(player) || !stamp.is_number_unsigned() || stamp == 0
            || std::ranges::any_of(restored, [&](const Departure& entry) { return entry.id == id; }))
            throw std::invalid_argument("Invalid matchmaking departure in node status");
        restored.push_back({id, player, stamp.get<uint64_t>()});
    }
    departures_ = std::move(restored);
}

void OnlineServer::apply_departure_policy(bool enabled, const Json& receipts, const Json& warnings) {
    departure_penalties_enabled_ = enabled;
    if (receipts.is_array() &&
        std::erase_if(departures_, [&](const Departure& item) { return std::ranges::find(receipts, Json(item.id)) != receipts.end(); }))
        departure_changed_ = true;
    if (!enabled || !warnings.is_array()) return;
    for (const auto& warning : warnings) {
        if (!warning.is_object()) continue;
        const auto id = warning.value("id", Json{});
        const auto player = warning.value("player", Json{});
        if (!id.is_string() || !hexadecimal(id.get_ref<const std::string&>(), 32) || !player.is_string()) continue;
        const auto& name = player.get_ref<const std::string&>();
        const auto connection = player_connection(name);
        const auto peer = peers_.find(connection);
        const auto& request = id.get_ref<const std::string&>();
        if (peer == peers_.end() || peer->second.departure_warning == request) continue;
        if (warn_match_departure(name, connection, request) == NoticeDelivery::sent) peer->second.departure_warning = request;
    }
}

Json OnlineServer::admin_players() const {
    auto players = Json::array();
    for (const auto& [connection, peer] : peers_) {
        if (peer.player.empty()) continue;
        if (const auto* info = gameplay_.session(connection)) {
            players.push_back({{"id", peer.player}, {"session", connection},
                               {"name", info->state ? info->state->name : std::string{}},
                               {"level", info->state ? info->state->level : std::string{}},
                               {"menu", !info->state || info->state->menu}, {"activity", info->activity}});
        }
    }
    return players;
}

}