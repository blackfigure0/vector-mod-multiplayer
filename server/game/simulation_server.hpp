#pragma once

#include "simulation/simulation_content.hpp"
#include "network/transport.hpp"
#include "protocol/protocol.hpp"
#include "gameplay/series_scoring.hpp"
#include "gameplay/hunter.hpp"

#include <memory>
#include <functional>
#include <set>

namespace multiplayer {

struct SimulationMember {
    Connection connection{};
    PlayerId player{};
    std::uint32_t epoch{};
    std::string level;
    std::uint64_t scene{};
};

struct SimulationResult {
    PlayerId player{};
    Event event{};
    double elapsed{};
};

struct SimulationScore { PlayerId player{}; ScoreCounts awards; };
struct SimulationAbilityRequest {
    std::uint64_t sequence{}, tick{};
    std::string kind;
};
struct SimulationObservation {
    PlayerId player{};
    HunterSample sample;
    std::vector<SimulationAbilityRequest> abilities;
};

class SimulationServer {
public:
    using ObservationHandler = std::function<void(const SimulationObservation&)>;
    SimulationServer(Transport& transport, std::shared_ptr<const SimulationContent> content)
        : transport_(transport), content_(std::move(content)) {}
    void synchronize(std::span<const SimulationMember> members, const RoundState& round);
    bool receive(Connection, std::string_view packet, const RoundState& round, double now);
    void tick(const RoundState& round, double now, const ObservationHandler& observe = {});
    bool request_ability(PlayerId player, const Json& message, const RoundState& round);
    bool owns(PlayerId player) const { return instances_.contains(player); }
    bool ready(PlayerId player) const;
    bool supports(Mode mode, std::string_view level) const;
    std::optional<InfectionTrack> infection_track(std::string_view level) const;
    bool apply_control(PlayerId player, simulation::WorldControl command);
    void synchronize_rules(const RoundState& round);
    ScoreCounts score_totals(std::string_view level) const { return content_->score_totals(level); }
    std::string_view fingerprint() const { return content_->fingerprint; }
    std::vector<SimulationResult> take_results() { return std::exchange(results_, {}); }
    std::vector<SimulationScore> take_scores() { return std::exchange(scores_, {}); }
    std::vector<SimulationObservation> take_observations() { return std::exchange(observations_, {}); }

private:
    struct Instance {
        std::uint64_t generation{}, seed{}, scene{};
        std::uint32_t epoch{};
        std::string level;
        unsigned bonuses{}, tricks{};
        float speed_bonus{};
        double release_at{};
        std::unique_ptr<simulation::WorldAuthority> authority;
        std::deque<SimulationAbilityRequest> abilities;
        std::uint64_t ability_sequence{}, ability_tick{};
        bool exit_closed{};
        bool ready{}, reported{}, failed{}, suppress_pursuer{}, caught{}, crouch_enabled{};
    };
    struct Repair {
        std::uint64_t id{}, generation{}, tick{}, confirmed_sequence{}, confirmed_directive{};
        std::vector<std::uint8_t> bytes;
        std::size_t acknowledged{}, sent{};
    };
    struct Observer {
        std::map<std::uint64_t, std::optional<std::uint64_t>> acknowledged;
        std::optional<Repair> repair;
        double last_repair{-10};
    };
    Transport& transport_;
    std::shared_ptr<const SimulationContent> content_;
    std::map<Connection, SimulationMember> members_;
    std::set<Connection> competitors_;
    std::map<Connection, Observer> observers_;
    std::map<PlayerId, Instance> instances_;
    std::set<simulation::EntityId> broken_glass_;
    std::vector<SimulationResult> results_;
    std::vector<SimulationScore> scores_;
    std::vector<SimulationObservation> observations_;
    std::uint32_t round_{};
    std::uint64_t next_generation_{1}, next_repair_{1};
    double next_frame_{};

    bool send(Connection connection, std::string_view bytes, bool reliable);
    void broadcast(std::string_view bytes);
    bool describe(Connection connection, PlayerId player, const Instance& instance);
    bool begin(Connection connection, const Json& message, const RoundState& round);
    bool repair(Connection connection, std::uint64_t generation, double now);
    bool send_chunk(Connection connection, Repair& repair);
    Instance* instance(std::uint64_t generation);
    void observe_world(PlayerId player, Instance& world, const RoundState& round, double release,
                       const ObservationHandler& observe);
};

}