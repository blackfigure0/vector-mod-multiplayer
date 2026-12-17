#include "world.hpp"

#include <algorithm>
#include <limits>
#include <functional>
#include <stdexcept>

namespace multiplayer::simulation {
namespace {

ActionId compile_action(TriggerProgram& program, const AuthoredElement& authored) {
    static const std::set<std::string> supported{"Camera", "Wait", "SetVariable", "AppendValue", "Press",
        "ForceAnimation", "Control", "EndGame", "SetTimer", "Spawn", "Choose", "Activate", "ModelExecute",
        "Kill", "Sound", "Tutorial", "MessageOnScreen", "Execute", "ShowLog", "Transform"};
    if (!supported.contains(authored.tag)) throw std::invalid_argument("Unsupported world script action: " + authored.tag);
    if (program.actions.size() >= 100'000) throw std::invalid_argument("World script action count limit");
    const auto id = static_cast<ActionId>(program.actions.size());
    program.actions.push_back({authored, {}});
    if (authored.tag == "Choose") {
        for (const auto& child : authored.children) {
            const auto child_id = compile_action(program, child);
            program.actions[id].children.push_back(child_id);
        }
    }
    return id;
}

std::uint64_t event_key(std::size_t loop, std::size_t event) {
    return (static_cast<std::uint64_t>(loop) << 32) | event;
}

std::uint64_t actor_event_key(ActorId actor, std::size_t loop, std::size_t event) {
    return (static_cast<std::uint64_t>(actor) << 48) | event_key(loop, event);
}

}

void SimulationWorld::compile_triggers() {
    for (const auto& runner : level_.runners) {
        if (runner.kind != RunnerKind::trigger) continue;
        if (!runner.trigger_program) throw std::invalid_argument("Missing compiled trigger program: " + runner.name);
        TriggerProgram program;
        const auto& encoded = *runner.trigger_program;
        if (const auto* initial = encoded.child("Init")) {
            for (const auto& variable : initial->children)
                if (variable.tag == "SetVariable") program.variables["_" + variable.text("Name")] = declare_script_variable(variable.text("Value"));
        }
        program.variables.try_emplace("_$AI", declare_script_variable("-1"));
        program.variables.try_emplace("_$Active", declare_script_variable("1"));
        program.variables.try_emplace("_$Node", declare_script_variable("COM"));
        for (const auto name : {"_$Model", "_$Key", "_$ActionID"}) program.variables.try_emplace(name, declare_script_variable(""));
        for (const auto& loop : encoded.children) {
            if (loop.tag != "Loop") continue;
            ScriptLoopDefinition definition;
            if (const auto* events = loop.child("Events")) definition.events = events->children;
            if (const auto* conditions = loop.child("Conditions")) definition.conditions = conditions->children;
            if (const auto* actions = loop.child("Actions"))
                for (const auto& action : actions->children) definition.actions.push_back(compile_action(program, action));
            if (definition.events.size() > 4096) throw std::invalid_argument("World script event count limit");
            program.loops.push_back(std::move(definition));
        }
        if (program.loops.size() > 4096) throw std::invalid_argument("World script loop count limit");
        state_.triggers.emplace(runner.id, TriggerState{program.variables, {}, {}, {}, false});
        programs_.emplace(runner.id, std::move(program));
    }
}

ScriptScalar SimulationWorld::value(EntityId trigger, std::string_view text) {
    return evaluate_script(text, [&](std::string_view name) { return resolve(trigger, name); });
}

ScriptScalar SimulationWorld::resolve(EntityId trigger, std::string_view text, unsigned depth) {
    if (depth > 64) throw std::invalid_argument("Cyclic world script variable reference");
    auto& variables = state_.triggers.at(trigger).variables;
    if (text.starts_with('_')) {
        const auto found = variables.find(std::string(text));
        if (found == variables.end()) throw std::invalid_argument("Unknown variable " + std::string(text) + " in trigger " + level_.runners[trigger].name);
        if (found->second.formula.empty()) return found->second.scalar;
        return evaluate_script(found->second.formula, [&](std::string_view name) { return resolve(trigger, name, depth + 1); });
    }
    if (!text.starts_with("?getModel[")) throw std::invalid_argument("Unknown world script query: " + std::string(text));
    const auto end = text.find(']');
    if (end == text.npos) throw std::invalid_argument("Unclosed world model query");
    const auto model_name = evaluate_script(text.substr(10, end - 10), [&](std::string_view name) { return resolve(trigger, name, depth + 1); });
    auto* target = model(script_string(model_name));
    if (!target) return std::int32_t{0};
    auto property = text.substr(end + 1);
    if (!property.starts_with('.')) throw std::invalid_argument("Missing world model query property");
    property.remove_prefix(1);
    auto node_id = assets_.skeleton.find("COM");
    if (property.starts_with("getNode[")) {
        const auto node_end = property.find(']');
        if (node_end == property.npos) throw std::invalid_argument("Unclosed world node query");
        const auto node_name = evaluate_script(property.substr(8, node_end - 8), [&](std::string_view name) { return resolve(trigger, name, depth + 1); });
        node_id = assets_.skeleton.find(script_string(node_name));
        property.remove_prefix(node_end + 1);
        if (!property.starts_with('.')) throw std::invalid_argument("Missing world node query property");
        property.remove_prefix(1);
    }
    if (!node_id) return std::int32_t{0};
    const auto& movement = target->movement;
    const auto point = movement.skeleton.nodes[*node_id].current;
    const auto origin = state_.runners[trigger].position;
    if (property == "AI") return static_cast<std::int32_t>(movement.ai);
    if (property == "localPositionX") return static_cast<std::int32_t>(point.x - origin.x);
    if (property == "localPositionY") return static_cast<std::int32_t>(point.y - origin.y);
    if (property == "worldPositionX") return static_cast<std::int32_t>(point.x);
    if (property == "worldPositionY") return static_cast<std::int32_t>(point.y);
    if (property == "direction") return std::int32_t{point.x > movement.skeleton.nodes[*node_id].previous.x ? 1 : -1};
    if (property == "isControlled") return std::int32_t{movement.allow_input ? 1 : 0};
    if (property == "isCameraFollow") return std::int32_t{state_.camera.follow == movement.id ? 1 : 0};
    if (property == "animationName") return movement.playback.move.empty() ? ScriptScalar{std::numeric_limits<std::int32_t>::max()} : ScriptScalar{movement.playback.move};
    if (property == "animationFrame") return static_cast<std::int32_t>(current_move_frame(movement.playback));
    throw std::invalid_argument("Unsupported world model property: " + std::string(property));
}

bool SimulationWorld::condition(EntityId trigger, const AuthoredElement& condition) {
    bool result{};
    if (condition.tag == "Operator") {
        const auto is_or = condition.text("Type") == "Or";
        result = !is_or;
        for (const auto& child : condition.children) {
            const auto matches = this->condition(trigger, child);
            if (is_or) result |= matches; else result &= matches;
        }
    } else {
        const auto first = value(trigger, condition.text("Value1", condition.text("Value")));
        const auto second = value(trigger, condition.text("Value2", condition.text("Than")));
        if (condition.tag == "Equal") result = script_equal(first, second);
        else if (condition.tag == "Greater") result = script_integer(first) > script_integer(second);
        else if (condition.tag == "Less") result = script_integer(first) < script_integer(second);
        else if (condition.tag == "GreaterEqual") result = script_integer(first) >= script_integer(second);
        else if (condition.tag == "LessEqual") result = script_integer(first) <= script_integer(second);
        else throw std::invalid_argument("Unsupported world script condition: " + condition.tag);
    }
    return condition.integer("Not") != 0 ? !result : result;
}

namespace {

bool overlaps_nodes(const SkeletonDefinition& rig, const SkeletonState& body, const QuadGeometry& region,
                    std::string_view names) {
    while (!names.empty()) {
        const auto split = names.find('|');
        const auto token = names.substr(0, split);
        const auto id = rig.find(token);
        if (!id) throw std::invalid_argument("Unknown trigger collision node: " + std::string(token));
        if (region.contains(body.nodes[*id].current)) return true;
        if (split == names.npos) break;
        names.remove_prefix(split + 1);
    }
    return false;
}

bool line_side(const NodeState& sample, Vector3 origin, bool vertical, std::int32_t offset) {
    const auto axis = vertical ? &Vector3::x : &Vector3::y;
    const auto threshold = static_cast<int>(origin.*axis + static_cast<float>(offset));
    const bool beyond = static_cast<int>(sample.current.*axis) >= threshold;
    const bool positive = !vertical || sample.current.x - sample.previous.x > 0;
    return beyond == positive;
}

template<class T, class Equal>
bool changed_sample(std::map<std::uint64_t, T>& history, std::uint64_t key, const T& sample, Equal equal) {
    const auto [it, first] = history.try_emplace(key, sample);
    if (first) return false;
    const bool changed = !equal(it->second, sample);
    it->second = sample;
    return changed;
}

}

void SimulationWorld::fire(EntityId trigger, std::string_view event, std::optional<ActorId> actor_id,
                           std::string_view key, std::optional<std::uint64_t> event_index) {
    auto& variables = state_.triggers.at(trigger).variables;
    if (!state_.runners[trigger].enabled) return;
    const bool enabled = script_integer(resolve(trigger, "_$Active")) == 1;
    if (!enabled && event != "Activate" && event != "Timeout") return;
    if (actor_id && actor(*actor_id).movement.skeleton.ragdoll && event != "Collision") return;

    const auto& loops = programs_.at(trigger).loops;
    const auto matches = [&](std::size_t index) {
        const auto& loop = loops[index];
        for (std::size_t i = 0; i < loop.events.size(); ++i) {
            if (event != loop.events[i].tag) continue;
            if (event_index && *event_index != event_key(index, i)) continue;
            if (actor_id) variables["_$Model"] = {actor(*actor_id).movement.name, {}};
            if (event == "KeyPressed") variables["_$Key"] = {std::string(key), {}};
            if (event == "Activate") variables["_$ActionID"] = {std::string(key), {}};
            if (std::ranges::all_of(loop.conditions, [&](const auto& test) { return condition(trigger, test); })) return true;
        }
        return false;
    };

    std::vector<ScriptJob> ready;
    for (std::size_t index = 0; index < loops.size(); ++index) {
        if (!matches(index)) continue;
        auto& job = ready.emplace_back();
        job.trigger = trigger;
        for (const auto action : loops[index].actions) job.actions.emplace_back().action = action;
    }
    if (ready.empty()) return;
    for (auto& job : ready) {
        state_.pending_jobs.push_back(std::move(job));
        if (!processing_jobs_) process_jobs();
    }
    variables["_$Model"] = {std::string{}, {}};
    if (level_.runners[trigger].authored.text("Statistic") == "Glass")
        emit(WorldNoticeKind::effect, "glass-break", actor_id, trigger);
}

void SimulationWorld::collide_trigger(EntityId id, WorldActor& target) {
    const auto& runner = state_.runners[id];
    if (!runner.enabled) return;
    const auto& definition = level_.runners[id];
    if (options_.shared_stage) {
        if (definition.name == "TriggerVictory" && state_.control.exit_closed) return;
        if (definition.name == "TriggerDoor" && std::ranges::any_of(exits_, [id](const auto& door) { return door.trigger == id; })) return;
    }
    auto& movement = target.movement;
    const auto filter = script_integer(resolve(id, "_$AI"));
    const bool eligible = filter == -1 || filter == movement.ai;
    const bool member = target.active_triggers.contains(id);
    const bool overlapping = eligible && overlaps_nodes(assets_.skeleton, movement.skeleton,
        runner_geometry(definition, runner), script_string(resolve(id, "_$Node")));
    if (member == overlapping) return;
    if (overlapping) {
        for (const auto event : {"Enter", "Collision"}) fire(id, event, movement.id);
        target.active_triggers.insert(id);
        return;
    }

    if (eligible) fire(id, "Exit", movement.id);
    target.active_triggers.erase(id);
    if (!movement.delayed_reaction) return;
    const auto& pending = assets_.rules.reactions[*movement.delayed_reaction];
    if (pending.trigger_name != definition.name) return;
    std::optional<unsigned> first;
    if (pending.first_frame >= 0) first = static_cast<unsigned>(pending.first_frame);
    force_actor_move(assets_, movement, pending.move, pending.reverse, first);
    movement.delayed_reaction.reset();
}

void SimulationWorld::trigger_edges(WorldActor& target) {
    const auto snapshot = target.active_triggers;
    const auto& movement = target.movement;
    for (const auto id : snapshot) {
        auto& state = state_.triggers.at(id);
        const auto& loops = programs_.at(id).loops;
        state.variables["_$Model"] = {movement.name, {}};
        const auto changed = [&](const AuthoredElement& watch, std::uint64_t key) {
            if (watch.tag == "ValueChange")
                return changed_sample(state.watched_values, key, value(id, watch.text("Value")), script_equal);
            if (watch.tag != "Line") return false;
            const auto node = assets_.skeleton.require(script_string(resolve(id, "_$Node")));
            const bool vertical = script_string(value(id, watch.text("Type"))) == "Vertical";
            const auto offset = script_integer(value(id, watch.text("Position")));
            const bool side = line_side(movement.skeleton.nodes[node], state_.runners[id].position, vertical, offset);
            return changed_sample(state.line_sides, key, side, std::equal_to<>{});
        };
        for (std::size_t loop = 0; loop < loops.size(); ++loop) {
            const auto& events = loops[loop].events;
            for (std::size_t index = 0; index < events.size(); ++index) {
                if (changed(events[index], actor_event_key(movement.id, loop, index)))
                    fire(id, events[index].tag, movement.id, {}, event_key(loop, index));
            }
        }
        state.variables["_$Model"] = {std::string{}, {}};
    }
}

void SimulationWorld::trigger_visibility() {
    const auto& camera = state_.camera;
    const auto half_height = 214.f / camera.zoom;
    const auto half_width = half_height * (4.f / 3.f);
    const Bounds view{camera.current.x - half_width, camera.current.y - half_height, half_width * 2, half_height * 2};
    for (auto& [id, state] : state_.triggers) {
        const auto visible = state_.runners[id].enabled && runner_geometry(level_.runners[id], state_.runners[id]).bounds.intersects(view);
        if (visible != state.visible) { state.visible = visible; fire(id, visible ? "OnShow" : "OnHide"); }
    }
}

}