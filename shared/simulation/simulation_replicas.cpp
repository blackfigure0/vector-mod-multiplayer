#include "simulation_replicas.hpp"

#include <algorithm>
#include <stdexcept>

namespace multiplayer {
namespace {

using namespace simulation;

std::uint64_t counter(const Json& message, std::string_view name) {
    const auto value = message.find(name);
    if (value == message.end() || (!value->is_number_unsigned() && !value->is_number_integer()) ||
        (!value->is_number_unsigned() && value->get<std::int64_t>() < 0)) throw std::invalid_argument("Invalid simulation counter: " + std::string(name));
    return value->get<std::uint64_t>();
}

}

void SimulationReplicas::context(std::uint32_t round, PlayerId player, std::span<const PlayerId> preserve_independent) {
    if (round == round_ && player == player_) return;
    if (player != player_) entries_.clear();
    else std::erase_if(entries_, [&](const auto& entry) {
        return !entry.second.free_roam || std::ranges::find(preserve_independent, entry.second.player) == preserve_independent.end();
    });
    for (auto& [generation, entry] : entries_) entry.round = round;
    if (repair_ && !entries_.contains(repair_->generation)) repair_.reset();
    if (!entries_.contains(requested_repair_)) requested_repair_ = 0;
    std::erase_if(reconciled_, [&](auto generation) { return !entries_.contains(generation); });
    round_ = round; player_ = player; next_ack_ = 0; last_repair_request_ = -10;
}

void SimulationReplicas::require_send(std::string packet, bool reliable) {
    if (!send_(std::move(packet), reliable)) throw std::runtime_error("Could not queue authoritative simulation traffic");
}

SimulationReplicas::Entry* SimulationReplicas::find(PlayerId player) {
    for (auto& [generation, entry] : entries_) if (entry.player == player) return &entry;
    return nullptr;
}

SimulationReplicas::Entry* SimulationReplicas::own() { return find(player_); }

void SimulationReplicas::remove(PlayerId player) {
    for (const auto& [generation, entry] : entries_) if (entry.player == player) {
        if (repair_ && repair_->generation == generation) repair_.reset();
        if (requested_repair_ == generation) requested_repair_ = 0;
        std::erase(reconciled_, generation);
    }
    std::erase_if(entries_, [&](const auto& entry) { return entry.second.player == player; });
}

void SimulationReplicas::describe(const Json& message) {
    if (counter(message, "round") != round_) return;
    if (message.value("resources", Json{}) != content_->fingerprint) throw std::invalid_argument("Server simulation data does not match this client");
    const auto player = integer(message.value("player", Json{}), UINT16_MAX);
    const auto epoch = integer(message.value("epoch", Json{}), UINT32_MAX);
    const auto generation = counter(message, "generation"), seed = counter(message, "seed");
    const auto& level = message.value("level", Json{});
    const auto suppress_pursuer = message.value("suppress_pursuer", false);
    const auto free_roam = message.value("free_roam", false);
    const auto scene = message.contains("scene") ? counter(message, "scene") : 0;
    const auto released_at = number(message.value("release_at", Json(0.)));
    const auto coin_chance = number(message.value("coin_spawn_chance", Json(1.)));
    if (!coin_chance || *coin_chance < 0 || *coin_chance > 1) throw std::invalid_argument("Invalid authoritative coin spawn chance");
    if (!released_at || *released_at < 0 || (free_roam && !scene)) throw std::invalid_argument("Invalid independent world lifecycle");
    if (!player || !*player || !epoch || !generation || !level.is_string() || !content_->find(level.get_ref<const std::string&>()))
        throw std::invalid_argument("Invalid authoritative world descriptor");
    if (const auto existing = entries_.find(generation); existing != entries_.end()) {
        if (existing->second.player != *player || existing->second.epoch != *epoch || existing->second.seed != seed ||
            existing->second.level != level.get_ref<const std::string&>() || existing->second.suppress_pursuer != suppress_pursuer
            || existing->second.free_roam != free_roam || existing->second.scene != scene || existing->second.coin_spawn_chance != *coin_chance)
            throw std::invalid_argument("Conflicting authoritative world descriptor");
        return;
    }
    remove(static_cast<PlayerId>(*player));
    if (entries_.size() >= max_players) throw std::invalid_argument("Too many authoritative worlds");
    Entry entry;
    entry.player = static_cast<PlayerId>(*player); entry.generation = generation; entry.seed = seed; entry.epoch = *epoch;
    entry.round = round_; entry.level = level.get<std::string>();
    entry.suppress_pursuer = suppress_pursuer;
    entry.free_roam = free_roam; entry.scene = scene; entry.release_at = *released_at;
    WorldOptions options; options.seed = seed; options.suppress_pursuer = suppress_pursuer;
    options.allows_pause = free_roam;
    options.shared_stage = !free_roam;
    entry.coin_spawn_chance = options.coin_spawn_chance = static_cast<float>(*coin_chance);
    entry.prediction = std::make_unique<WorldPrediction>(content_->assets, *content_->find(entry.level), options, generation);
    entries_.emplace(generation, std::move(entry));
}

void SimulationReplicas::begin_repair(const Json& message) {
    const auto generation = counter(message, "generation");
    if (!entries_.contains(generation)) return;
    const auto total = counter(message, "bytes"), transfer = counter(message, "transfer");
    if (!transfer || total < 20 || total > maximum_world_checkpoint_bytes * 2 + 20)
        throw std::invalid_argument("Invalid authoritative repair size");
    Repair repair;
    repair.generation = generation; repair.transfer = transfer; repair.total = static_cast<std::size_t>(total);
    repair.tick = counter(message, "tick"); repair.confirmed_sequence = counter(message, "sequence");
    repair.confirmed_directive = counter(message, "directive_sequence");
    repair.bytes.reserve(repair.total); repair_ = std::move(repair); requested_repair_ = generation;
}

void SimulationReplicas::chunk(std::string_view packet) {
    const auto chunk = read_repair_chunk(packet);
    if (!entries_.contains(chunk.generation)) return;
    if (!repair_ || repair_->generation != chunk.generation || repair_->transfer != chunk.transfer ||
        repair_->bytes.size() != chunk.offset || chunk.bytes.size() > repair_->total - repair_->bytes.size())
        throw std::invalid_argument("Out-of-order authoritative repair chunk");
    repair_->bytes.insert(repair_->bytes.end(), chunk.bytes.begin(), chunk.bytes.end());
    if (repair_->bytes.size() == repair_->total) {
        const auto state = read_world_checkpoint(decode_checkpoint_delta(repair_->bytes));
        if (state.tick != repair_->tick) throw std::invalid_argument("Authoritative repair tick mismatch");
        auto& entry = entries_.at(chunk.generation);
        entry.prediction->repair(chunk.generation, repair_->confirmed_sequence, state, repair_->confirmed_directive);
        entry.needs_repair = false; ++entry.repairs; reconciled_.push_back(chunk.generation);
        require_send(write_repair_acknowledgement({chunk.generation, chunk.transfer, repair_->bytes.size()}), true);
        repair_.reset(); requested_repair_ = 0;
    } else require_send(write_repair_acknowledgement({chunk.generation, chunk.transfer, repair_->bytes.size()}), true);
}

bool SimulationReplicas::receive(std::string_view packet) {
    if (packet.starts_with("VAI1")) {
        const auto command = read_input_command(packet);
        const auto entry = entries_.find(command.generation);
        if (entry != entries_.end() && entry->second.prediction->accept(command)) reconciled_.push_back(command.generation);
        return true;
    }
    if (packet.starts_with("VAD1")) {
        const auto directive = read_world_directive(packet);
        const auto entry = entries_.find(directive.generation);
        if (entry != entries_.end() && entry->second.prediction->accept(directive)) reconciled_.push_back(directive.generation);
        return true;
    }
    if (packet.starts_with("VAF2")) {
        const auto frame = read_authority_frame(packet);
        const auto found = entries_.find(frame.generation);
        if (found == entries_.end() || (repair_ && repair_->generation == frame.generation)) return true;
        auto& entry = found->second;
        const auto result = entry.prediction->receive(frame);
        if (result == Reconciliation::advanced) { ++entry.reconciliations; reconciled_.push_back(frame.generation); }
        else if (result == Reconciliation::divergent || result == Reconciliation::history_gap) entry.needs_repair = true;
        return true;
    }
    if (packet.starts_with("VAC1")) { chunk(packet); return true; }
    if (!packet.starts_with('J')) return false;
    const auto message = read_control(packet);
    if (!message) return false;
    const auto type = message->value("type", Json{});
    if (type == "simulation_start") describe(*message);
    else if (type == "simulation_release") {
        if (counter(*message, "round") != round_) return true;
        const auto found = entries_.find(counter(*message, "generation"));
        if (found == entries_.end()) return true;
        const auto released_at = number(message->value("release_at", Json{}));
        if (!found->second.free_roam || !released_at || *released_at <= 0
            || (found->second.release_at && found->second.release_at != *released_at))
            throw std::invalid_argument("Invalid independent world release");
        found->second.release_at = *released_at;
    }
    else if (type == "simulation_stop") {
        if (counter(*message, "round") != round_) return true;
        const auto found = entries_.find(counter(*message, "generation"));
        if (found != entries_.end()) remove(found->second.player);
    }
    else if (type == "simulation_epoch") {
        if (counter(*message, "round") != round_) return true;
        const auto generation = counter(*message, "generation");
        const auto found = entries_.find(generation);
        if (found == entries_.end()) return true;
        const auto player = counter(*message, "player"), epoch = counter(*message, "epoch");
        if (player != found->second.player || !epoch || epoch > UINT32_MAX) throw std::invalid_argument("Invalid simulation epoch binding");
        found->second.epoch = std::max(found->second.epoch, static_cast<std::uint32_t>(epoch));
        if (message->contains("scene")) found->second.scene = counter(*message, "scene");
    }
    else if (type == "simulation_repair") begin_repair(*message);
    else if (type == "simulation_error") throw std::runtime_error("Server simulation failed");
    else return false;
    return true;
}

void SimulationReplicas::acknowledge(double now) {
    if (now < next_ack_) return;
    next_ack_ = now + .05;
    std::vector<WorldAcknowledgement> acknowledgements;
    for (const auto& [generation, entry] : entries_) acknowledgements.push_back({generation, entry.prediction->confirmed().state().tick});
    if (!acknowledgements.empty()) require_send(write_authority_acknowledgements(acknowledgements), false);
    if (repair_ || now - last_repair_request_ < 1.) return;
    if (requested_repair_ && now - last_repair_request_ >= 2.) requested_repair_ = 0;
    if (requested_repair_) return;
    for (const auto& [generation, entry] : entries_) if (entry.needs_repair) {
        requested_repair_ = generation; last_repair_request_ = now;
        require_send(write_repair_request(generation), true); break;
    }
}

void SimulationReplicas::press(ActionKey key) {
    auto* entry = own();
    if (!entry) return;
    require_send(write_input_command(entry->prediction->press(key)), true);
}

void SimulationReplicas::stamp_ability(Json& message) {
    auto* entry = own();
    if (!entry || entry->free_roam || entry->ability_sequence == UINT64_MAX)
        throw std::runtime_error("The authoritative ability input context is unavailable");
    message["simulation"] = {{"generation", entry->generation}, {"sequence", ++entry->ability_sequence},
                             {"tick", entry->prediction->predicted().state().tick}};
}

}