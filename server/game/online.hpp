#pragma once

#include "network/network_transport.hpp"
#include "protocol/online_wire.hpp"
#include "game_server.hpp"

#include <array>
#include <map>
#include <set>

namespace multiplayer {

inline constexpr unsigned ticket_ttl_seconds = 60;
using NodeKey = std::array<uint8_t, 32>;

std::optional<NodeKey> parse_node_key(std::string_view text) noexcept;
std::string authenticate(std::span<const uint8_t> key, std::string_view text);

enum class NodeAdmission { ticket, open };

struct OnlineNode {
    std::string node;
    std::string region;
    std::string room;
    NodeKey key;
    unsigned capacity = server_capacity_limit;
    std::string instance;
    NodeAdmission admission = NodeAdmission::ticket;
};

std::optional<std::string> open_admission_player(const Json& hello);

struct TicketIdentity {
    std::string player;
    std::string nickname;
};

class TicketVerifier final {
public:
    explicit TicketVerifier(OnlineNode node) : node_(std::move(node)) {}
    std::optional<TicketIdentity> consume(std::string_view ticket, uint64_t unix_time);
    [[nodiscard]] const OnlineNode& node() const noexcept { return node_; }

private:
    OnlineNode node_;
    std::map<std::string, uint64_t, std::less<>> used_;
};

class OnlineServer final : public TransportEvents {
public:
    enum class NoticeDelivery { sent, session_gone, failed };

    OnlineServer(Transport& transport, OnlineNode node);
    void connected(Connection) override;
    void disconnected(Connection) override;
    void disconnected(Connection, std::string_view, DisconnectOrigin) override;
    void message(Connection, std::string_view) override;
    void set_time(double now, uint64_t unix_time) noexcept;
    void tick(double now, uint64_t unix_time);
    void accepting(bool value) noexcept { accepting_ = value; }
    void ban(std::string player);
    void replace_bans(std::set<std::string, std::less<>> bans);
    void kick(std::string_view player);
    bool disconnect_session(std::string_view player, Connection session);
    NoticeDelivery warn_match_departure(std::string_view player, Connection session, std::string_view request);
    Json departure_reports() const;
    bool take_departure_change() noexcept { return std::exchange(departure_changed_, false); }
    void restore_departures(const Json&);
    void apply_departure_policy(bool enabled, const Json& receipts, const Json& warnings);
    [[nodiscard]] Json admin_players() const;
    void apply_reservation(const Json&);
    Json reservation_status() const;
    Json active_players() const;
    [[nodiscard]] GameServer& gameplay() noexcept { return gameplay_; }
    [[nodiscard]] const GameServer& gameplay() const noexcept { return gameplay_; }
    [[nodiscard]] std::size_t player_count() const noexcept { return gameplay_.player_count(); }

private:
    struct Budget {
        std::optional<double> last;
        double tokens{};
        bool take(double now, double rate, double burst, double count = 1) noexcept;
    };
    struct Peer {
        double deadline;
        std::string player;
        Budget auth, control, poses, bytes;
        unsigned invalid{};
        std::string departure_warning;
    };
    enum class SeatState { held, rejected, started };
    struct Reservation {
        std::string id;
        Mode mode;
        std::size_t level;
        std::uint64_t expires;
        std::vector<std::string> players;
        bool start;
        SeatState state = SeatState::rejected;
    };

    enum class Admission { accepted, rejected, banned, duplicate_identity, full, closed };
    Admission authorize(Connection, Peer&, std::string_view);
    void reject(Connection, const char* reason, DisconnectCode code);
    void record_departure(std::string_view player);
    bool pending_departure(std::string_view player) const;
    bool departure_capacity() const noexcept;
    Connection player_connection(std::string_view) const;
    std::size_t held_for_others(std::string_view player) const;
    void start_reserved_match();

    Transport& transport_;
    TicketVerifier tickets_;
    GameServer gameplay_;
    std::map<Connection, Peer> peers_;
    std::set<std::string, std::less<>> banned_;
    std::optional<Reservation> reservation_;
    struct Departure {
        std::string id;
        std::string player;
        uint64_t occurred_at;
    };
    static constexpr std::size_t maximum_departures = 64;
    std::vector<Departure> departures_;
    bool departure_penalties_enabled_{};
    bool departure_changed_{};
    double now_{};
    uint64_t unix_time_{};
    bool accepting_ = true;
};

}