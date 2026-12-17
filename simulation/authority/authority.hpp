#pragma once

#include "world/world_checkpoint.hpp"
#include "tick_rate.hpp"

namespace multiplayer::simulation {

inline constexpr unsigned maximum_prediction_ticks = 60;
inline constexpr unsigned maximum_input_lead_ticks = 24;
inline constexpr unsigned authority_history_ticks = 600;

struct InputCommand {
    std::uint64_t generation{}, sequence{}, tick{};
    ActionKey key{ActionKey::none};
    bool operator==(const InputCommand&) const = default;
};

struct WorldDirective {
    std::uint64_t generation{}, sequence{}, tick{};
    WorldControl control;
    bool operator==(const WorldDirective&) const = default;
};

struct AuthorityFrame {
    std::uint64_t generation{}, base_tick{}, tick{}, confirmed_sequence{}, digest{};
    std::vector<InputCommand> commands;
    std::uint64_t confirmed_directive{};
    std::vector<WorldDirective> directives;
};

enum class InputAdmission { accepted, duplicate, wrong_generation, invalid_sequence, invalid_key, too_far_ahead, capacity };
enum class Reconciliation { advanced, obsolete, history_gap, divergent };

class WorldAuthority {
public:
    WorldAuthority(const SimulationAssets& assets, const LevelAssets& level, WorldOptions options, std::uint64_t generation);
    InputAdmission submit(InputCommand command);
    WorldDirective control(WorldControl command);
    void advance();
    AuthorityFrame frame(std::uint64_t baseline_tick) const;
    const SimulationWorld& world() const { return world_; }
    std::uint64_t generation() const { return generation_; }
    std::optional<InputCommand> last_submitted_input() const { return pending_.empty() ? std::nullopt : std::optional(pending_.back()); }

private:
    SimulationWorld world_;
    std::uint64_t generation_{}, submitted_sequence_{}, confirmed_sequence_{}, last_scheduled_tick_{};
    std::deque<InputCommand> pending_, applied_;
    std::uint64_t directive_sequence_{}, confirmed_directive_{};
    std::deque<WorldDirective> pending_directives_, applied_directives_;
};

class WorldPrediction {
public:
    WorldPrediction(const SimulationAssets& assets, const LevelAssets& level, WorldOptions options, std::uint64_t generation);
    InputCommand press(ActionKey key);
    bool accept(InputCommand command);
    bool accept(WorldDirective command);
    bool advance();
    Reconciliation receive(const AuthorityFrame& frame);
    void repair(std::uint64_t generation, std::uint64_t confirmed_sequence, const WorldState& state,
                std::uint64_t confirmed_directive = 0);
    const SimulationWorld& predicted() const { return predicted_; }
    const SimulationWorld& confirmed() const { return confirmed_; }
    const std::deque<InputCommand>& pending() const { return pending_; }
    std::uint64_t confirmed_sequence() const { return confirmed_sequence_; }
    std::uint64_t replayed_ticks() const { return replayed_ticks_; }

private:
    SimulationWorld confirmed_, predicted_;
    std::uint64_t generation_{}, sequence_{}, confirmed_sequence_{}, replayed_ticks_{};
    std::deque<InputCommand> pending_;
    std::uint64_t confirmed_directive_{};
    std::deque<WorldDirective> pending_directives_;
    void replay(std::uint64_t target_tick);
    void apply_prediction_commands();
};

}