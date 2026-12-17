#pragma once

#include "simulation_content.hpp"
#include "authority/authority_wire.hpp"
#include "protocol/protocol.hpp"

#include <functional>

namespace multiplayer {

class SimulationReplicas {
public:
    using Sender = std::function<bool(std::string, bool)>;
    struct Entry {
        PlayerId player{};
        std::uint32_t epoch{}, round{};
        std::uint64_t generation{}, seed{}, scene{};
        std::string level;
        bool suppress_pursuer{}, free_roam{};
        double release_at{};
        float coin_spawn_chance{1.f};
        std::unique_ptr<simulation::WorldPrediction> prediction;
        bool needs_repair{};
        unsigned reconciliations{}, repairs{};
        std::uint64_t ability_sequence{};
    };

    SimulationReplicas(std::shared_ptr<const SimulationContent> content, Sender sender)
        : content_(std::move(content)), send_(std::move(sender)) {}
    void context(std::uint32_t round, PlayerId player, std::span<const PlayerId> preserve_independent = {});
    bool receive(std::string_view packet);
    void acknowledge(double now);
    void press(simulation::ActionKey key);
    void stamp_ability(Json& message);
    void remove(PlayerId player);
    Entry* own();
    Entry* find(PlayerId player);
    std::map<std::uint64_t, Entry>& entries() { return entries_; }
    const std::map<std::uint64_t, Entry>& entries() const { return entries_; }
    std::vector<std::uint64_t> take_reconciled() { return std::exchange(reconciled_, {}); }
    std::uint64_t repairing() const { return repair_ ? repair_->generation : requested_repair_; }

private:
    struct Repair {
        std::uint64_t generation{}, transfer{}, tick{}, confirmed_sequence{}, confirmed_directive{};
        std::size_t total{};
        std::vector<std::uint8_t> bytes;
    };
    std::shared_ptr<const SimulationContent> content_;
    Sender send_;
    std::map<std::uint64_t, Entry> entries_;
    std::vector<std::uint64_t> reconciled_;
    std::optional<Repair> repair_;
    std::uint32_t round_{};
    PlayerId player_{};
    std::uint64_t requested_repair_{};
    double next_ack_{}, last_repair_request_{-10};
    void describe(const Json& message);
    void begin_repair(const Json& message);
    void chunk(std::string_view packet);
    void require_send(std::string packet, bool reliable);
};

}