#include "simulation_server.hpp"
#include "authority/authority_wire.hpp"
#include "simulation/simulation_contact.hpp"
#include "simulation/simulation_lifecycle.hpp"

#include <algorithm>
#include <cmath>
#include <iostream>

namespace multiplayer {
namespace {

bool signals_victory(const simulation::AuthoredElement& node) {
    if (node.tag == "EndGame" && node.text("Result") == "Win") return true;
    return std::ranges::any_of(node.children, signals_victory);
}

using namespace simulation;

std::optional<std::uint64_t> counter(const Json& message, std::string_view field) {
    const auto found = message.find(field);
    if (found == message.end() || (!found->is_number_unsigned() && !found->is_number_integer()) ||
        (found->is_number_integer() && !found->is_number_unsigned() && found->get<std::int64_t>() < 0)) return {};
    return found->get<std::uint64_t>();
}

std::uint64_t take(std::string_view& packet) {
    if (packet.size() < 8) throw std::invalid_argument("Truncated simulation acknowledgement");
    std::uint64_t result{};
    for (unsigned i = 0; i < 8; ++i) result |= static_cast<std::uint64_t>(static_cast<unsigned char>(packet[i])) << (i * 8);
    packet.remove_prefix(8); return result;
}

}

bool SimulationServer::send(Connection connection, std::string_view bytes, bool reliable) {
    if (transport_.send(connection, bytes, reliable)) return true;
    if (reliable) transport_.close(connection, "Authoritative simulation delivery failed", DisconnectCode::delivery);
    return false;
}

void SimulationServer::broadcast(std::string_view bytes) {
    for (const auto connection : competitors_) send(connection, bytes, true);
}

bool SimulationServer::supports(Mode mode, std::string_view level) const {
    return content_->supports_mode(mode) && content_->find(level);
}

std::optional<InfectionTrack> SimulationServer::infection_track(std::string_view level) const {
    const auto* assets = content_->find(level);
    if (!assets) return {};
    const auto player = std::ranges::find_if(assets->models, [](const auto& model) {
        return model.text("Name") == "Player";
    });
    if (player == assets->models.end()) return {};
    const auto spawn = player->text("BirthSpawn");
    std::optional<double> start, finish;
    for (const auto& runner : assets->runners) {
        if (runner.kind == simulation::RunnerKind::spawn && runner.name == spawn) start = runner.position.x;
        if (runner.kind != simulation::RunnerKind::trigger) continue;
        const auto& program = runner.trigger_program ? *runner.trigger_program : runner.authored;
        if (signals_victory(program) && (!finish || runner.position.x > *finish)) finish = runner.position.x;
    }
    if (!start || !finish || *finish <= *start) return {};
    return InfectionTrack{*start, *finish};
}

bool SimulationServer::ready(PlayerId player) const {
    const auto found = instances_.find(player);
    return found != instances_.end() && found->second.ready && !found->second.failed;
}

bool SimulationServer::request_ability(PlayerId player, const Json& message, const RoundState& round) {
    const auto kind = message.value("kind", Json{});
    if (kind != "shoot") return false;
    const auto fields = message.find("simulation");
    if (fields == message.end() || !fields->is_object()) return false;
    const auto generation = counter(*fields, "generation"), sequence = counter(*fields, "sequence"), tick = counter(*fields, "tick");
    if (!generation || !*generation || !sequence || !*sequence || !tick) return false;
    const auto found = instances_.find(player);
    if (found == instances_.end() || found->second.generation != *generation)
        return *generation < next_generation_;
    auto& world = found->second;
    if (!world.ready || world.failed || round.round != round_ || round.mode != Mode::hunter
        || round.phase != Phase::running || player != round.hunter) return true;
    const auto member = round.players.find(player);
    if (member == round.players.end() || member->second.life != Life::running) return true;
    if (*sequence <= world.ability_sequence) return true;
    if (world.abilities.size() >= 128) return false;
    const auto current = world.authority->world().state().tick;
    if (*tick > current && *tick - current > maximum_input_lead_ticks) return false;
    world.ability_sequence = *sequence;
    if (*tick < current && current - *tick > maximum_input_lead_ticks) return true;
    world.ability_tick = std::max({*tick, current, world.ability_tick});
    world.abilities.push_back({*sequence, world.ability_tick, kind.get<std::string>()});
    return true;
}

bool SimulationServer::apply_control(PlayerId player, WorldControl command) {
    const auto found = instances_.find(player);
    if (found == instances_.end() || !found->second.ready || found->second.failed || !valid_world_control(command)) return false;
    broadcast(write_world_directive(found->second.authority->control(command)));
    return true;
}

void SimulationServer::synchronize_rules(const RoundState& round) {
    const bool closing = round.exit_closed_at || round.outcome == Outcome::hunter_finished
        || ((round.phase == Phase::stopping || round.phase == Phase::results)
            && std::ranges::any_of(round.players, [](const auto& entry) { return entry.second.life == Life::finished; })
            && std::ranges::all_of(round.players, [&](const auto& entry) {
                const auto& member = entry.second;
                return entry.first == round.hunter || member.infectious_at || member.life == Life::finished
                    || member.life == Life::left || member.life == Life::dead || member.life == Life::caught;
            }));
    for (auto& [player, world] : instances_) {
        if (!world.ready || world.failed) continue;
        const auto member = round.players.find(player);
        if (member == round.players.end()) continue;
        if (closing && !world.exit_closed) {
            const bool passed = member->second.life == Life::finished;
            world.exit_closed = apply_control(player, {WorldControlKind::close_exit, passed ? 1.f : 0.f});
        }
        if (member->second.life == Life::caught && !world.caught && round.outcome != Outcome::hunter_finished) {
            world.caught = apply_control(player, {WorldControlKind::caught});
        }
        const auto speed = infection_run_bonus(round, member->second);
        if (speed != world.speed_bonus && apply_control(player, {WorldControlKind::speed_bonus, speed})) world.speed_bonus = speed;
        const bool crouch = round.mode == Mode::hunter && round.hunter != player && !terminal(member->second.life);
        if (crouch != world.crouch_enabled && apply_control(player, {WorldControlKind::crouch_enabled, crouch ? 1.f : 0.f}))
            world.crouch_enabled = crouch;
    }
}

void SimulationServer::synchronize(std::span<const SimulationMember> members, const RoundState& round) {
    const auto independent = [&](PlayerId player) {
        const auto participant = round.players.find(player);
        return independent_simulation(round.mode, round.phase, participant != round.players.end() && participant->second.life != Life::left);
    };
    if (round_ != round.round) {
        round_ = round.round; next_frame_ = 0;
        std::erase_if(instances_, [&](const auto& entry) {
            const auto packet = control({{"type", "simulation_stop"}, {"round", round_}, {"generation", entry.second.generation}});
            broadcast(packet);
            return true;
        });
        results_.clear(); scores_.clear(); observations_.clear(); broken_glass_.clear();
    }
    members_.clear();
    competitors_.clear();
    for (const auto& member : members) {
        members_.emplace(member.connection, member);
        if (!independent(member.player)) competitors_.insert(member.connection);
    }
    std::erase_if(observers_, [&](const auto& row) { return !competitors_.contains(row.first); });
    std::erase_if(instances_, [&](const auto& row) {
        const auto& world = row.second;
        const bool remove = independent(row.first) || !std::ranges::any_of(members, [&](const auto& member) {
            return member.player == row.first && member.level == world.level;
        });
        if (remove) {
            const auto packet = control({{"type", "simulation_stop"}, {"round", round_}, {"generation", world.generation}});
            broadcast(packet);
        }
        return remove;
    });
    for (auto& [player, world] : instances_) {
        const auto member = std::ranges::find(members, player, &SimulationMember::player);
        if (member == members.end() || member->epoch == world.epoch) continue;
        world.epoch = member->epoch;
        world.scene = member->scene;
        const auto packet = control({{"type", "simulation_epoch"}, {"round", round_}, {"player", player},
            {"generation", world.generation}, {"epoch", world.epoch}, {"scene", world.scene}});
        broadcast(packet);
    }
    for (auto& [connection, observer] : observers_) {
        std::erase_if(observer.acknowledged, [&](const auto& acknowledged) { return !instance(acknowledged.first); });
        if (observer.repair && !instance(observer.repair->generation)) observer.repair.reset();
    }
}

bool SimulationServer::describe(Connection connection, PlayerId player, const Instance& instance) {
    if (!send(connection, control({{"type", "simulation_start"}, {"player", player}, {"generation", instance.generation},
        {"seed", instance.seed}, {"round", round_}, {"epoch", instance.epoch}, {"resources", content_->fingerprint},
        {"level", instance.level}, {"suppress_pursuer", instance.suppress_pursuer}, {"free_roam", false},
        {"scene", instance.scene}, {"release_at", instance.release_at}, {"coin_spawn_chance", content_->coin_spawn_chance}}), true)) return false;
    observers_[connection].acknowledged.try_emplace(instance.generation);
    return true;
}

bool SimulationServer::begin(Connection connection, const Json& message, const RoundState& round) {
    const auto& member = members_.at(connection);
    const auto participant = round.players.find(member.player);
    const bool independent = independent_simulation(round.mode, round.phase,
        participant != round.players.end() && participant->second.life != Life::left);
    if (independent) return true;
    if (!supports(round.mode, member.level)
        || member.level != round.level || !round.players.contains(member.player)
        || terminal(round.players.at(member.player).life) || !active(round.phase)
        || counter(message, "round") != round.round || counter(message, "epoch") != member.epoch ||
        message.value("resources", Json{}) != content_->fingerprint) return false;
    auto found = instances_.find(member.player);
    if (found == instances_.end()) {
        if (next_generation_ == UINT64_MAX) return false;
        Instance created;
        created.generation = next_generation_++; created.seed = created.generation * 7919 + member.player;
        created.epoch = member.epoch;
        created.scene = member.scene;
        created.level = member.level;
        created.suppress_pursuer = uses_contact(round.mode);
        WorldOptions options; options.seed = created.seed; options.suppress_pursuer = created.suppress_pursuer;
        options.allows_pause = false;
        options.shared_stage = true;
        options.coin_spawn_chance = content_->coin_spawn_chance;
        created.authority = std::make_unique<WorldAuthority>(content_->assets, *content_->find(member.level), options, created.generation);
        found = instances_.emplace(member.player, std::move(created)).first;
        bool delivered = false;
        for (const auto& [target, peer] : members_) {
            if (!competitors_.contains(target)) continue;
            const auto sent = describe(target, member.player, found->second);
            if (target == connection) delivered = sent;
        }
        if (!delivered) return false;
    } else if (!describe(connection, member.player, found->second)) return false;
    for (const auto& [player, other] : instances_) if (player != member.player) {
        if (!describe(connection, player, other)) return false;
    }
    return true;
}

SimulationServer::Instance* SimulationServer::instance(std::uint64_t generation) {
    for (auto& [player, world] : instances_) if (world.generation == generation) return &world;
    return nullptr;
}

bool SimulationServer::send_chunk(Connection connection, Repair& repair) {
    const auto count = std::min(maximum_repair_chunk_bytes, repair.bytes.size() - repair.acknowledged);
    const auto packet = write_repair_chunk({repair.generation, repair.id, repair.acknowledged,
        std::span(repair.bytes).subspan(repair.acknowledged, count)});
    if (!send(connection, packet, true)) return false;
    repair.sent = repair.acknowledged + count;
    return true;
}

bool SimulationServer::repair(Connection connection, std::uint64_t generation, double now) {
    auto* world = instance(generation);
    const auto found = observers_.find(connection);
    if (!world || found == observers_.end() || !found->second.acknowledged.contains(generation)) return false;
    auto& observer = found->second;
    if (observer.repair) return true;
    if (now - observer.last_repair < 1.) return true;
    observer.last_repair = now;
    const auto frame = world->authority->frame(world->authority->world().state().tick);
    Repair repair;
    repair.id = next_repair_++; repair.generation = generation; repair.tick = frame.tick;
    repair.confirmed_sequence = frame.confirmed_sequence;
    repair.confirmed_directive = frame.confirmed_directive;
    repair.bytes = encode_checkpoint_delta(save_world_checkpoint(world->authority->world().state()));
    observer.repair = std::move(repair);
    auto& transfer = *observer.repair;
    return send(connection, control({{"type", "simulation_repair"}, {"generation", generation}, {"transfer", transfer.id},
        {"tick", transfer.tick}, {"sequence", transfer.confirmed_sequence}, {"directive_sequence", transfer.confirmed_directive},
        {"bytes", transfer.bytes.size()}}), true) && send_chunk(connection, transfer);
}

bool SimulationServer::receive(Connection connection, std::string_view packet, const RoundState& round, double now) {
    if (!members_.contains(connection)) return false;
    const auto& member = members_.at(connection);
    try {
        if (packet.starts_with('J')) {
            const auto message = read_control(packet);
            if (!message) return false;
            const auto type = message->value("type", Json{});
            if (type == "simulation_begin") {
                if (const auto requested = counter(*message, "round"); requested && *requested < round.round) return true;
                return begin(connection, *message, round);
            }
            if (type == "simulation_ready") {
                const auto found = instances_.find(member.player);
                const auto generation = counter(*message, "generation");
                if (generation && *generation < next_generation_ && !instance(*generation)) return true;
                if (found == instances_.end() || generation != found->second.generation) return false;
                auto& world = found->second;
                world.ready = true; return true;
            }
            return false;
        }
        if (!competitors_.contains(connection)) return true;
        if (packet.starts_with("VAI1")) {
            const auto command = read_input_command(packet);
            if (command.generation < next_generation_ && !instance(command.generation)) return true;
            const auto found = instances_.find(member.player);
            if (found == instances_.end() || !found->second.ready || found->second.failed) return false;
            if (command.key == ActionKey::pause || command.key == ActionKey::resume) return false;
            const auto result = found->second.authority->submit(command);
            if (result == InputAdmission::accepted) {
                const auto scheduled = found->second.authority->last_submitted_input();
                if (!scheduled) throw std::logic_error("Accepted authority command is missing from its execution queue");
                broadcast(write_input_command(*scheduled));
            }
            return result == InputAdmission::accepted || result == InputAdmission::duplicate;
        }
        if (packet.starts_with("VAB1")) {
            const auto acknowledgements = read_authority_acknowledgements(packet);
            const auto observer = observers_.find(connection);
            for (const auto& acknowledgement : acknowledgements) {
                const auto* world = instance(acknowledgement.generation);
                if (!world && acknowledgement.generation < next_generation_) continue;
                if (!world || acknowledgement.tick > world->authority->world().state().tick
                    || observer == observers_.end() || !observer->second.acknowledged.contains(acknowledgement.generation)) return false;
            }
            for (const auto& acknowledgement : acknowledgements) {
                if (!instance(acknowledgement.generation)) continue;
                auto& current = observer->second.acknowledged.at(acknowledgement.generation);
                current = std::max(current.value_or(0), acknowledgement.tick);
            }
            return true;
        }
        const auto kind = packet.substr(0, 4); packet.remove_prefix(std::min(packet.size(), std::size_t{4}));
        const auto generation = take(packet);
        auto* world = instance(generation);
        if (!world && generation < next_generation_) return true;
        if (!world || !observers_.contains(connection) || !observers_.at(connection).acknowledged.contains(generation)) return false;
        if (kind == "VAX1") return packet.empty() && repair(connection, generation, now);
        if (kind == "VAA1") {
            const auto tick = take(packet);
            if (!packet.empty() || tick > world->authority->world().state().tick) return false;
            auto& current = observers_[connection].acknowledged[generation]; current = std::max(current.value_or(0), tick);
            return true;
        }
        if (kind == "VAK1") {
            const auto transfer = take(packet), offset = take(packet);
            auto& pending = observers_[connection].repair;
            if (!packet.empty() || !pending || pending->generation != generation || pending->id != transfer || offset != pending->sent) return false;
            pending->acknowledged = static_cast<std::size_t>(offset);
            if (pending->acknowledged == pending->bytes.size()) {
                observers_[connection].acknowledged[generation] = pending->tick; pending.reset(); return true;
            }
            return send_chunk(connection, *pending);
        }
    } catch (const std::invalid_argument&) { return false; }
    return false;
}

void SimulationServer::observe_world(PlayerId player, Instance& world, const RoundState& round, double release,
                                     const ObservationHandler& observe) {
    SimulationObservation observation{player, simulation_contact(content_->assets, world.authority->world(),
        world.epoch, round.round, release, round.mode == Mode::hunter), {}};
    while (!world.abilities.empty() && world.abilities.front().tick <= world.authority->world().state().tick) {
        observation.abilities.push_back(std::move(world.abilities.front()));
        world.abilities.pop_front();
    }
    observations_.push_back(std::move(observation));
    if (observe) observe(observations_.back());
}

void SimulationServer::tick(const RoundState& round, double now, const ObservationHandler& observe) {
    if (!std::isfinite(now) || round.round != round_) return;
    observations_.clear();
    for (auto& [player, world] : instances_) {
        const auto member = round.players.find(player);
        if (!world.ready || world.failed) continue;
        if (round.phase != Phase::running) world.abilities.clear();
        if (member == round.players.end() || round.phase == Phase::preparing || round.phase == Phase::countdown || !member->second.prepared) continue;
        const auto released_at = member->second.release_at;
        if (!released_at || now < released_at) continue;
        try {
            const auto desired = static_cast<std::uint64_t>(std::max(0., std::floor((now - released_at) * simulation_tick_rate + 1e-6)));
            if (desired > world.authority->world().state().tick + 120) throw std::runtime_error("Authoritative simulation clock backlog exceeded two seconds");
            if (!world.abilities.empty() && world.abilities.front().tick <= world.authority->world().state().tick)
                observe_world(player, world, round, released_at, observe);
            for (unsigned step = 0; step < 16 && world.authority->world().state().tick < desired; ++step) {
                world.authority->advance();
                for (const auto& notice : world.authority->world().notices()) {
                    if (notice.kind != WorldNoticeKind::effect || notice.text != "glass-break" || !notice.runner
                        || !broken_glass_.insert(*notice.runner).second) continue;
                    for (const auto& [other, peer] : instances_) {
                        if (other != player && peer.ready && !peer.failed && peer.level == world.level)
                            apply_control(other, {WorldControlKind::break_glass, static_cast<float>(*notice.runner)});
                    }
                }
                if (uses_contact(round.mode)) observe_world(player, world, round, released_at, observe);
            }
            const auto& state = world.authority->world().state();
            const auto& controlled = state.actors[world.authority->world().controlled_actor() - 1];
            if (!world.reported && (controlled.bonuses > world.bonuses || controlled.tricks > world.tricks)) {
                scores_.push_back({player, {controlled.bonuses - std::min(controlled.bonuses, world.bonuses),
                                           controlled.tricks - std::min(controlled.tricks, world.tricks)}});
            }
            world.bonuses = controlled.bonuses; world.tricks = controlled.tricks;
            if (!world.reported && state.outcome != WorldOutcome::running
                && (state.outcome != WorldOutcome::lost || !state.missed_wall_jump || !state.outcome_delay)) {
                results_.push_back({player, state.outcome == WorldOutcome::won ? Event::finished : Event::dead,
                                   static_cast<double>(state.tick) / simulation_tick_rate});
                world.reported = true;
            }
        } catch (const std::exception& error) {
            world.failed = true;
            std::cerr << "Authoritative world failed: " << error.what() << '\n';
            for (const auto& [connection, peer] : members_) if (peer.player == player)
                send(connection, control({{"type", "simulation_error"}, {"error", "Server simulation failed"}}), true);
            results_.push_back({player, Event::failed, 0});
        }
    }
    if (now < next_frame_) return;
    next_frame_ = now + 1. / 20;
    for (const auto connection : competitors_) for (const auto& [player, world] : instances_) {
        if (world.failed) continue;
        auto& observer = observers_[connection];
        if (observer.repair && observer.repair->generation == world.generation) continue;
        const auto acknowledged = observer.acknowledged.find(world.generation);
        if (acknowledged == observer.acknowledged.end()) continue;
        const auto tick = world.authority->world().state().tick;
        const auto baseline = acknowledged->second.value_or(0);
        if (tick - baseline <= authority_history_ticks) {
            const auto packet = write_authority_frame(world.authority->frame(baseline));
            if (packet.size() <= max_datagram_size - 32) {
                send(connection, packet, false);
                continue;
            }
        }
        if (acknowledged->second) repair(connection, world.generation, now);
    }
}

}