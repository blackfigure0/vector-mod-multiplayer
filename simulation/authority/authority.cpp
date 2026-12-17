#include "authority.hpp"

#include <algorithm>
#include <stdexcept>

namespace multiplayer::simulation {
namespace {

std::uint64_t digest(const SimulationWorld& world) { return checkpoint_digest(save_world_checkpoint(world.state())); }

}

WorldAuthority::WorldAuthority(const SimulationAssets& assets, const LevelAssets& level, WorldOptions options, std::uint64_t generation)
    : world_(assets, level, std::move(options)), generation_(generation) {
    if (!generation_) throw std::invalid_argument("Authority generation must be nonzero");
}

InputAdmission WorldAuthority::submit(InputCommand command) {
    if (command.generation != generation_) return InputAdmission::wrong_generation;
    if (!command.sequence) return InputAdmission::invalid_sequence;
    if (command.sequence <= submitted_sequence_) return InputAdmission::duplicate;
    if (command.sequence != submitted_sequence_ + 1) return InputAdmission::invalid_sequence;
    if (command.key <= ActionKey::none || command.key > ActionKey::resume) return InputAdmission::invalid_key;
    if (command.tick > world_.state().tick && command.tick - world_.state().tick > maximum_input_lead_ticks)
        return InputAdmission::too_far_ahead;
    if (pending_.size() >= 128) return InputAdmission::capacity;
    command.tick = std::max({command.tick, world_.state().tick, last_scheduled_tick_});
    pending_.push_back(command);
    submitted_sequence_ = command.sequence;
    last_scheduled_tick_ = command.tick;
    return InputAdmission::accepted;
}

void WorldAuthority::advance() {
    while (!pending_directives_.empty() && pending_directives_.front().tick <= world_.state().tick) {
        const auto directive = pending_directives_.front(); pending_directives_.pop_front();
        world_.control(directive.control); confirmed_directive_ = directive.sequence;
        applied_directives_.push_back(directive);
    }
    while (!pending_.empty() && pending_.front().tick <= world_.state().tick) {
        const auto command = pending_.front(); pending_.pop_front();
        world_.press(world_.controlled_actor(), command.key);
        confirmed_sequence_ = command.sequence;
        applied_.push_back(command);
    }
    world_.tick();
    while (!applied_.empty() && world_.state().tick - applied_.front().tick > authority_history_ticks) applied_.pop_front();
    while (!applied_directives_.empty() && world_.state().tick - applied_directives_.front().tick > authority_history_ticks)
        applied_directives_.pop_front();
}

WorldDirective WorldAuthority::control(WorldControl command) {
    if (!valid_world_control(command) || directive_sequence_ == UINT64_MAX || pending_directives_.size() >= 128)
        throw std::invalid_argument("Invalid authoritative world directive");
    const WorldDirective directive{generation_, ++directive_sequence_, world_.state().tick, command};
    pending_directives_.push_back(directive);
    return directive;
}

AuthorityFrame WorldAuthority::frame(std::uint64_t baseline_tick) const {
    if (baseline_tick > world_.state().tick || world_.state().tick - baseline_tick > authority_history_ticks)
        throw std::invalid_argument("Authority journal baseline expired");
    AuthorityFrame frame{generation_, baseline_tick, world_.state().tick, confirmed_sequence_, digest(world_), {}};
    for (const auto& command : applied_) if (command.tick >= baseline_tick) frame.commands.push_back(command);
    frame.confirmed_directive = confirmed_directive_;
    for (const auto& directive : applied_directives_) if (directive.tick >= baseline_tick) frame.directives.push_back(directive);
    return frame;
}

WorldPrediction::WorldPrediction(const SimulationAssets& assets, const LevelAssets& level, WorldOptions options, std::uint64_t generation)
    : confirmed_(assets, level, options), predicted_(assets, level, std::move(options)), generation_(generation) {
    if (!generation_) throw std::invalid_argument("Prediction generation must be nonzero");
}

InputCommand WorldPrediction::press(ActionKey key) {
    if (key <= ActionKey::none || key > ActionKey::resume || pending_.size() >= 128)
        throw std::invalid_argument("Invalid predicted input command");
    const InputCommand command{generation_, ++sequence_, predicted_.state().tick, key};
    pending_.push_back(command);
    return command;
}

bool WorldPrediction::accept(InputCommand command) {
    if (command.generation != generation_ || !command.sequence || command.key <= ActionKey::none || command.key > ActionKey::resume)
        throw std::invalid_argument("Invalid accepted prediction command");
    if (command.sequence <= confirmed_sequence_) return false;
    const auto existing = std::ranges::find_if(pending_, [&](const auto& pending) { return pending.sequence == command.sequence; });
    if (existing != pending_.end()) {
        if (existing->key != command.key) throw std::invalid_argument("Conflicting accepted command key");
        if (*existing == command) return false;
        *existing = command;
    } else {
        if (pending_.size() >= 128) throw std::invalid_argument("Accepted prediction command window overflow");
        const auto position = std::ranges::find_if(pending_, [&](const auto& pending) { return pending.sequence > command.sequence; });
        pending_.insert(position, command);
    }
    sequence_ = std::max(sequence_, command.sequence);
    replay(predicted_.state().tick);
    return true;
}

void WorldPrediction::apply_prediction_commands() {
    for (const auto& directive : pending_directives_)
        if (std::max(directive.tick, confirmed_.state().tick) == predicted_.state().tick) predicted_.control(directive.control);
    for (const auto& command : pending_)
        if (std::max(command.tick, confirmed_.state().tick) == predicted_.state().tick)
            predicted_.press(predicted_.controlled_actor(), command.key);
}

bool WorldPrediction::accept(WorldDirective command) {
    if (command.generation != generation_ || !command.sequence || !valid_world_control(command.control))
        throw std::invalid_argument("Invalid accepted world directive");
    if (command.sequence <= confirmed_directive_) return false;
    const auto existing = std::ranges::find(pending_directives_, command.sequence, &WorldDirective::sequence);
    if (existing != pending_directives_.end()) {
        if (*existing != command) throw std::invalid_argument("Conflicting accepted world directive");
        return false;
    }
    if (pending_directives_.size() >= 128) throw std::invalid_argument("Accepted world directive window overflow");
    const auto position = std::ranges::upper_bound(pending_directives_, command.sequence, {}, &WorldDirective::sequence);
    pending_directives_.insert(position, command);
    replay(predicted_.state().tick);
    return true;
}

bool WorldPrediction::advance() {
    if (predicted_.state().tick - confirmed_.state().tick >= maximum_prediction_ticks) return false;
    apply_prediction_commands();
    predicted_.tick();
    return true;
}

void WorldPrediction::replay(std::uint64_t target_tick) {
    predicted_.restore(confirmed_.state());
    const auto limit = std::min(target_tick, confirmed_.state().tick + maximum_prediction_ticks);
    while (predicted_.state().tick < limit) {
        apply_prediction_commands(); predicted_.tick(); ++replayed_ticks_;
    }
}

Reconciliation WorldPrediction::receive(const AuthorityFrame& frame) {
    if (frame.generation != generation_ || frame.tick < confirmed_.state().tick ||
        (frame.tick == confirmed_.state().tick && frame.confirmed_sequence <= confirmed_sequence_ &&
            frame.confirmed_directive <= confirmed_directive_)) return Reconciliation::obsolete;
    if (frame.base_tick > confirmed_.state().tick || frame.base_tick > frame.tick ||
        frame.tick - confirmed_.state().tick > authority_history_ticks || frame.commands.size() > authority_history_ticks * 4 ||
        frame.directives.size() > authority_history_ticks * 4)
        return Reconciliation::history_gap;
    auto candidate = confirmed_;
    std::uint64_t previous_sequence{}, previous_tick{};
    for (const auto& command : frame.commands) {
        if (command.generation != generation_ || command.key <= ActionKey::none || command.key > ActionKey::resume ||
            !command.sequence || command.sequence <= previous_sequence || command.tick < previous_tick ||
            command.tick < frame.base_tick || command.tick >= frame.tick) return Reconciliation::history_gap;
        previous_sequence = command.sequence; previous_tick = command.tick;
    }
    auto sequence = confirmed_sequence_;
    auto directive_sequence = confirmed_directive_;
    previous_sequence = previous_tick = 0;
    for (const auto& directive : frame.directives) {
        if (directive.generation != generation_ || !directive.sequence || directive.sequence <= previous_sequence ||
            directive.tick < previous_tick || directive.tick < frame.base_tick || directive.tick >= frame.tick ||
            !valid_world_control(directive.control)) return Reconciliation::history_gap;
        previous_sequence = directive.sequence; previous_tick = directive.tick;
    }
    std::size_t command{};
    std::size_t directive{};
    while (command < frame.commands.size() && frame.commands[command].tick < candidate.state().tick) ++command;
    while (directive < frame.directives.size() && frame.directives[directive].tick < candidate.state().tick) ++directive;
    while (candidate.state().tick < frame.tick) {
        while (directive < frame.directives.size() && frame.directives[directive].tick == candidate.state().tick) {
            const auto& control = frame.directives[directive++];
            if (control.sequence != directive_sequence + 1) return Reconciliation::history_gap;
            candidate.control(control.control); directive_sequence = control.sequence;
        }
        while (command < frame.commands.size() && frame.commands[command].tick == candidate.state().tick) {
            const auto& input = frame.commands[command++];
            if (input.sequence != sequence + 1) return Reconciliation::history_gap;
            candidate.press(candidate.controlled_actor(), input.key); sequence = input.sequence;
        }
        candidate.tick();
    }
    if (sequence != frame.confirmed_sequence || directive_sequence != frame.confirmed_directive) return Reconciliation::history_gap;
    if (digest(candidate) != frame.digest) return Reconciliation::divergent;
    const auto target = std::max(predicted_.state().tick, frame.tick);
    confirmed_.restore(candidate.state());
    confirmed_sequence_ = frame.confirmed_sequence;
    confirmed_directive_ = frame.confirmed_directive;
    sequence_ = std::max(sequence_, confirmed_sequence_);
    while (!pending_.empty() && pending_.front().sequence <= confirmed_sequence_) pending_.pop_front();
    while (!pending_directives_.empty() && pending_directives_.front().sequence <= confirmed_directive_) pending_directives_.pop_front();
    replay(target);
    return Reconciliation::advanced;
}

void WorldPrediction::repair(std::uint64_t generation, std::uint64_t confirmed_sequence, const WorldState& state,
                             std::uint64_t confirmed_directive) {
    if (generation != generation_) throw std::invalid_argument("World repair generation mismatch");
    const auto target = std::max(predicted_.state().tick, state.tick);
    confirmed_.restore(state);
    confirmed_sequence_ = confirmed_sequence;
    confirmed_directive_ = confirmed_directive;
    sequence_ = std::max(sequence_, confirmed_sequence_);
    while (!pending_.empty() && pending_.front().sequence <= confirmed_sequence_) pending_.pop_front();
    while (!pending_directives_.empty() && pending_directives_.front().sequence <= confirmed_directive_) pending_directives_.pop_front();
    replay(target);
}

}