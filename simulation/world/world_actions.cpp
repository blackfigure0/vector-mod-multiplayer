#include "world.hpp"

#include <algorithm>
#include <numeric>
#include <stdexcept>

namespace multiplayer::simulation {

void SimulationWorld::process_jobs() {
    if (processing_jobs_) return;
    processing_jobs_ = true;
    try {
        while (!state_.pending_jobs.empty()) {
            auto job = std::move(state_.pending_jobs.front());
            state_.pending_jobs.pop_front();
            if (!run_job(job)) state_.delayed_jobs.push_back(std::move(job));
        }
    } catch (...) {
        processing_jobs_ = false;
        throw;
    }
    processing_jobs_ = false;
}

bool SimulationWorld::run_job(ScriptJob& job) {
    while (job.cursor < job.actions.size()) {
        try {
            if (!run_action(job.trigger, job.actions[static_cast<std::size_t>(job.cursor)])) return false;
        } catch (const std::exception& error) {
            throw std::runtime_error("Trigger " + level_.runners[job.trigger].name + ", action " +
                programs_.at(job.trigger).actions.at(job.actions[static_cast<std::size_t>(job.cursor)].action).authored.tag + ": " + error.what());
        }
        ++job.cursor;
    }
    return true;
}

void SimulationWorld::tick_delayed_jobs() {
    auto delayed = std::move(state_.delayed_jobs);
    state_.delayed_jobs.clear();
    processing_jobs_ = true;
    try {
        for (auto& job : delayed) if (!run_job(job)) state_.delayed_jobs.push_back(std::move(job));
    } catch (...) {
        processing_jobs_ = false;
        throw;
    }
    processing_jobs_ = false;
    process_jobs();
}

bool SimulationWorld::run_action(EntityId trigger, ScriptProgress& progress) {
    if (progress.complete) return true;
    if (++action_budget_ > 10'000) throw std::runtime_error("World script action budget exceeded");
    const auto& definition = programs_.at(trigger).actions.at(progress.action);
    const auto& action = definition.authored;
    const auto argument = [&](std::string_view name, std::string fallback = {}) { return value(trigger, action.text(name, std::move(fallback))); };
    const auto target_model = [&]() -> WorldActor* {
        auto name = script_string(argument("Model"));
        if (name.starts_with('_')) name = script_string(resolve(trigger, name));
        return model(name);
    };
    const auto object = level_.runners[trigger].object;
    if (action.tag == "Transform") {
        if (!progress.initialized) {
            progress.duration = start_transformation(object, script_string(argument("Name")));
            progress.initialized = true;
        }
        if (progress.elapsed < progress.duration) {
            ++progress.elapsed;
            return false;
        }
    } else if (action.tag == "Wait") {
        const auto frames = script_integer(argument("Frames"));
        if (frames > 360'000) throw std::invalid_argument("World script wait limit");
        if (static_cast<std::int64_t>(progress.elapsed) <= frames) { ++progress.elapsed; return false; }
    } else if (action.tag == "Choose") {
        const auto order = script_string(argument("Order"));
        if (order != "Random" && order != "Straight" && order != "Sync") throw std::invalid_argument("Unknown script action order: " + order);
        if (!progress.initialized) {
            auto count = script_integer(argument("Set", "0"));
            if (count < 0) throw std::invalid_argument("Negative script choice count");
            if (count == 0 || static_cast<std::size_t>(count) > definition.children.size()) count = static_cast<int>(definition.children.size());
            std::vector<std::size_t> remaining(definition.children.size());
            std::iota(remaining.begin(), remaining.end(), 0);
            std::vector<std::size_t> selected;
            if (static_cast<std::size_t>(count) == remaining.size() && order != "Random") selected = remaining;
            else for (int i = 0; i < count; ++i) {
                const auto index = state_.random.index(remaining.size());
                selected.push_back(remaining[index]);
                remaining.erase(remaining.begin() + static_cast<std::ptrdiff_t>(index));
            }
            if (order == "Straight") std::sort(selected.begin(), selected.end());
            for (const auto index : selected) progress.children.push_back(ScriptProgress{definition.children[index]});
            progress.initialized = true;
            if (order == "Sync") {
                for (auto& child : progress.children) run_action(trigger, child);
                return false;
            }
        }
        if (order == "Sync") {
            bool complete = true;
            for (auto& child : progress.children) complete &= run_action(trigger, child);
            if (!complete) return false;
        } else {
            while (progress.cursor < progress.children.size()) {
                if (!run_action(trigger, progress.children[static_cast<std::size_t>(progress.cursor)])) return false;
                ++progress.cursor;
            }
        }
    } else if (action.tag == "SetVariable" || action.tag == "AppendValue") {
        const auto name = action.text("Name");
        if (name.starts_with('?')) throw std::invalid_argument("Assignment to world query is unsupported");
        auto& variables = state_.triggers.at(trigger).variables;
        const auto found = variables.find("_" + name);
        if (found == variables.end()) throw std::invalid_argument("Unknown script assignment: " + name);
        const auto source = argument("Value");
        if (action.tag == "SetVariable") {
            const bool missing_filter = name == "$AI" && action.text("Value") == "_FollowAI"
                && level_.runners[trigger].name == "TriggerSlide" && script_string(source).empty();
            if (!missing_filter) found->second = {source, {}};
        } else {
            auto current = resolve(trigger, "_" + name);
            if (std::holds_alternative<std::string>(source)) {
                if (!std::holds_alternative<std::string>(current)) throw std::invalid_argument("Text append to numeric world variable");
                found->second = {script_string(current) + script_string(source), {}};
            } else if (std::holds_alternative<std::int32_t>(current)) {
                const auto sum = static_cast<std::int64_t>(script_integer(current)) + script_integer(source);
                if (sum < INT32_MIN || sum > INT32_MAX) throw std::invalid_argument("World variable integer overflow");
                found->second = {static_cast<std::int32_t>(sum), {}};
            } else found->second = {script_number(current) + script_number(source), {}};
        }
    } else if (action.tag == "Press") {
        if (auto* target = target_model()) {
            target->movement.input.press(parse_action_key(script_string(argument("Key"))));
            target->movement.script_input = true;
        }
    } else if (action.tag == "ForceAnimation") {
        const auto move = script_string(argument("Name"));
        if (auto* target = target_model(); target && !move.empty()) {
            const auto first = script_integer(argument("Frame", "-1"));
            target->movement.slope_slowdown = 0;
            force_actor_move(assets_, target->movement, move, script_integer(argument("Reversed", "0")) == 1,
                first < 0 ? std::nullopt : std::optional<unsigned>(static_cast<unsigned>(first)));
            emit(WorldNoticeKind::movement, target->movement.playback.move, target->movement.id, trigger);
        }
    } else if (action.tag == "Control") {
        if (auto* target = target_model()) {
            target->movement.allow_input = script_string(argument("Switch")) == "On";
            target->movement.input.clear();
            target->movement.script_input = false;
        }
    } else if (action.tag == "EndGame") {
        if (auto* target = target_model()) {
            const auto result = script_string(argument("Result"));
            const auto frames = script_integer(argument("Frames", "80"));
            if (frames < 0 || frames > 360'000) throw std::invalid_argument("Invalid world outcome delay");
            const auto outcome = result == "Win" ? WorldOutcome::won : result == "Loss" ? WorldOutcome::lost
                : result == "Death" ? WorldOutcome::dead : throw std::invalid_argument("Unknown world outcome: " + result);
            apply_outcome(outcome, target->movement.id, static_cast<unsigned>(frames));
        }
    } else if (action.tag == "SetTimer") {
        state_.triggers.at(trigger).timer = script_integer(argument("Frames"));
    } else if (action.tag == "Spawn") {
        if (auto* target = target_model()) {
            const auto name = script_string(argument("Spawn"));
            const auto found = std::find_if(level_.runners.begin(), level_.runners.end(), [&](const auto& runner) {
                return runner.kind == RunnerKind::spawn && runner.object == object && runner.name == name;
            });
            if (found != level_.runners.end()) spawn(target->movement.id, found->id);
            else if (target->movement.id == controlled_) throw std::invalid_argument("Missing local scripted spawn: " + name);
            else {
                withdraw(target->movement.id);
                emit(WorldNoticeKind::diagnostic, "Missing local scripted spawn: " + name, target->movement.id, trigger);
            }
        }
    } else if (action.tag == "Activate") {
        const auto key = script_string(argument("ActionID"));
        for (const auto& [id, program] : programs_) if (in_object(id, object, true)) fire(id, "Activate", {}, key);
    } else if (action.tag == "Kill") {
        if (auto* target = target_model()) ragdoll_actor(target->movement);
    } else if (action.tag == "Sound") {
        const auto sound = script_string(argument("Name"));
        if (!sound.empty()) emit(WorldNoticeKind::sound, sound, {}, trigger);
    } else if (action.tag == "Camera") {
        auto& camera = state_.camera;
        if (action.attributes.contains("Follow")) {
            auto name = script_string(argument("Follow"));
            if (name.starts_with('_')) name = script_string(resolve(trigger, name));
            if (auto* target = model(name)) camera.follow = target->movement.id;
            else camera.follow.reset();
        }
        if (action.attributes.contains("Zoom")) camera.zoom = std::clamp(script_number(argument("Zoom")) * .5f, .1f, 1.3f);
        if (action.attributes.contains("Smoothness")) {
            camera.fluency = script_number(argument("Smoothness"));
            if (camera.fluency < 0) throw std::invalid_argument("Negative world camera fluency");
        }
        if (action.attributes.contains("Stop")) {
            camera.follow.reset();
            const auto point = camera.target_current + (camera.target_current - camera.target_previous) * 20.f;
            camera.target_current = camera.target_previous = point;
        }
        emit(WorldNoticeKind::camera, {}, {}, trigger);
    } else if (action.tag == "ModelExecute") {
        const auto name = script_string(argument("AnimName"));
        const auto first = script_integer(argument("AnimFrame"));
        for (auto& primitive : state_.primitives) {
            const auto& runner = level_.runners[primitive.runner];
            if (runner.object == object && runner.authored.integer("Type") != 0) {
                primitive.requested_move = name;
                primitive.requested_frame = first;
            }
        }
    } else if (action.tag == "Execute") {
        for (const auto& runner : level_.runners) {
            if (runner.object != object) continue;
            if (runner.kind == RunnerKind::image && runner.authored.integer("Type") == 2) state_.runners[runner.id].enabled = false;
            if (runner.kind == RunnerKind::animation || runner.kind == RunnerKind::particle)
                emit(WorldNoticeKind::runner_execution, runner.name, {}, runner.id);
        }
    } else if (action.tag == "MessageOnScreen") {
        emit(WorldNoticeKind::message, script_string(argument("Text")), {}, trigger, script_integer(argument("Frames")));
        notices_.back().parameters = action.attributes;
        state_.presentation.back().notice.parameters = action.attributes;
    } else if (action.tag == "Tutorial") {
        emit(WorldNoticeKind::message, "Tutorial", {}, trigger);
        notices_.back().parameters = action.attributes;
        state_.presentation.back().notice.parameters = action.attributes;
    } else if (action.tag == "ShowLog") {
        emit(WorldNoticeKind::diagnostic, script_string(argument("Text", action.text("Message"))), {}, trigger);
    } else throw std::invalid_argument("Unsupported world script action: " + action.tag);
    progress.complete = true;
    return true;
}

}