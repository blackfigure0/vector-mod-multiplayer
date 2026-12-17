#include "world.hpp"

#include <algorithm>
#include <cmath>
#include <charconv>
#include <limits>
#include <stdexcept>

namespace multiplayer::simulation {
namespace {

struct PathTerm {
    Vector3 control;
    double coefficient, left_power, right_power;

    double weight(float time) const {
        return coefficient * std::pow(1.f - time, left_power) * std::pow(time, right_power);
    }
};

Vector3 sample_path(std::span<const PathTerm> path, float time) {
    double x = 0, y = 0;
    for (const auto& term : path) {
        const double scale = term.weight(time);
        x += term.control.x * scale;
        y += term.control.y * scale;
    }
    if (std::abs(x) > INT32_MAX || std::abs(y) > INT32_MAX)
        throw std::invalid_argument("Transformation path coordinate overflow");
    return {static_cast<float>(std::trunc(x)), static_cast<float>(std::trunc(y)), 0};
}

TransformationInterval compile_interval(const AuthoredElement& source) {
    constexpr float max_duration = 360'000;
    const auto duration = source.number("FramesToMove");
    if (duration < 1 || duration > max_duration) throw std::invalid_argument("Invalid transformation interval duration");
    const auto delay = source.number("Delay");
    if (delay < 0 || delay > max_duration) throw std::invalid_argument("Invalid transformation interval timing");
    const auto count = source.children.size();
    std::vector<PathTerm> path;
    for (const auto& point : source.children) {
        if (point.tag != "Point") throw std::invalid_argument("Unsupported transformation path element: " + point.tag);
        const auto i = path.size();
        const auto degree = count - 1;
        const double coefficient = i && i < degree ? static_cast<double>(degree) : 1.;
        path.push_back({{point.number("X"), point.number("Y"), 0}, coefficient,
                        static_cast<double>(degree - i), static_cast<double>(i)});
    }
    if (count < 2 || count > 32) throw std::invalid_argument("Invalid transformation path size");

    TransformationInterval interval;
    interval.delay = static_cast<unsigned>(std::ceil(delay));
    interval.steps.resize(static_cast<unsigned>(duration));
    const auto first = path.front().control;
    Vector3 cursor{std::trunc(first.x), std::trunc(first.y), 0};
    const auto append = [&](Vector3 next) {
        const auto change = next - cursor;
        cursor = next;
        return Vector3{std::round(change.x * 100.f) / 100.f, std::round(change.y * 100.f) / 100.f, 0};
    };
    float time = 0;
    const float increment = 1.f / static_cast<float>(interval.steps.size());
    for (auto& step : std::span(interval.steps).first(interval.steps.size() - 1)) {
        time += increment;
        step = append(sample_path(path, time));
    }
    interval.steps.back() = append(path.back().control);
    return interval;
}

void compile_properties(std::vector<TransformationDefinition>& definitions, const AuthoredElement& properties,
                        std::uint32_t object, std::optional<EntityId> runner) {
    const auto* dynamic = properties.child("Dynamic");
    if (!dynamic) return;
    for (const auto& authored : dynamic->children) {
        if (authored.tag != "Transformation") continue;
        TransformationDefinition definition;
        definition.name = authored.text("Name"); definition.object = object; definition.runner = runner;
        if (definition.name.empty()) throw std::invalid_argument("Unnamed world transformation");
        for (const auto& channel : authored.children) {
            if (channel.tag == "Color") {
                const auto frames = channel.number("Frames", 1);
                if (frames < 1 || frames > 360'000) throw std::invalid_argument("Invalid transformation color duration");
                TransformationDefinition::Color color;
                color.frames = static_cast<unsigned>(frames);
                if (!channel.text("ColorStart").empty()) color.start = transformation_color(channel.text("ColorStart"));
                if (!channel.text("ColorFinish").empty()) color.finish = transformation_color(channel.text("ColorFinish"));
                definition.frames += color.frames;
                if (definition.frames > 360'000) throw std::invalid_argument("World transformation duration limit");
                definition.colors.push_back(color);
                continue;
            }
            if (channel.tag != "Move") throw std::invalid_argument("Unsupported world transformation channel: " + channel.tag);
            TransformationMotion motion;
            motion.cycles = channel.integer("Cycle");
            const auto cycle_from = channel.integer("CycleFromInterval");
            if (motion.cycles < -1 || motion.cycles > 360'000 || cycle_from < 0) throw std::invalid_argument("Invalid transformation cycle");
            motion.cycle_from = static_cast<unsigned>(cycle_from);
            for (const auto& interval : channel.children) {
                if (interval.tag != "MoveInterval") throw std::invalid_argument("Unsupported movement transformation interval");
                motion.intervals.push_back(compile_interval(interval));
                if (definition.frames + motion.intervals.back().steps.size() > 360'000)
                    throw std::invalid_argument("World transformation duration limit");
                definition.frames += static_cast<unsigned>(motion.intervals.back().steps.size());
            }
            if (motion.intervals.empty() || motion.cycle_from >= motion.intervals.size())
                throw std::invalid_argument("Invalid transformation interval cycle origin");
            definition.motions.push_back(std::move(motion));
        }
        if ((definition.motions.empty() && definition.colors.empty()) || definitions.size() >= 100'000)
            throw std::invalid_argument("Invalid world transformation count");
        definitions.push_back(std::move(definition));
    }
}

Vector3 advance_motion(const TransformationMotion& definition, TransformationMotionState& state) {
    const auto seek = [&](unsigned index) {
        state.interval = index;
        state.step = 0;
        if (index < definition.intervals.size()) state.delay = definition.intervals[index].delay;
    };
    if (state.complete) return {};
    if (state.interval == definition.intervals.size()) {
        state.complete = state.remaining_cycles == 0;
        if (state.complete) return {};
        if (state.remaining_cycles > 0) --state.remaining_cycles;
        seek(definition.cycle_from);
    }
    if (state.delay) {
        --state.delay;
        return {};
    }
    const auto& samples = definition.intervals[state.interval].steps;
    const auto displacement = samples.at(state.step++);
    if (state.step == samples.size()) seek(state.interval + 1);
    return displacement;
}

}

std::array<float, 4> transformation_color(std::string_view hex) {
    if (hex.starts_with('#')) hex.remove_prefix(1);
    if (hex.size() != 6 && hex.size() != 8) throw std::invalid_argument("Invalid transformation color");
    std::array<float, 4> result{0, 0, 0, 1};
    for (std::size_t channel = 0; channel < hex.size() / 2; ++channel) {
        unsigned value{};
        const auto text = hex.substr(channel * 2, 2);
        const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value, 16);
        if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size()) throw std::invalid_argument("Invalid transformation color component");
        result[channel] = static_cast<float>(value) / 255.f;
    }
    return result;
}

std::vector<TransformationDefinition> compile_transformations(const LevelAssets& level) {
    std::vector<TransformationDefinition> definitions;
    for (const auto& runner : level.runners)
        if (const auto* properties = runner.authored.child("Properties")) compile_properties(definitions, *properties, runner.object, runner.id);
    for (const auto& object : level.objects)
        for (const auto& properties : object.properties) compile_properties(definitions, properties, object.id, {});
    return definitions;
}

unsigned SimulationWorld::start_transformation(std::uint32_t object, std::string_view name) {
    std::vector<std::uint32_t> selected;
    const auto search = [&](auto&& recurse, std::uint32_t current) -> void {
        std::optional<std::uint32_t> found;
        for (std::size_t index = 0; index < transformations_.size(); ++index) {
            const auto& definition = transformations_[index];
            if (definition.object == current && definition.name == name) found = static_cast<std::uint32_t>(index);
        }
        if (found) { selected.push_back(*found); return; }
        for (const auto child : level_.objects.at(current).children) recurse(recurse, child);
    };
    search(search, object);
    unsigned frames{};
    for (const auto index : selected) {
        const auto& definition = transformations_[index];
        frames = std::max(frames, definition.frames);
        for (const auto& runner : level_.runners) {
            if (definition.runner ? runner.id != *definition.runner : !in_object(runner.id, definition.object, true)) continue;
            if (definition.runner)
                std::erase_if(state_.transformations, [&](const auto& active) { return active.definition == index && active.runner == runner.id; });
            if (state_.transformations.size() >= 100'000) throw std::runtime_error("Active world transformation limit");
            TransformationState state; state.definition = index; state.runner = runner.id;
            for (const auto& motion : definition.motions)
                state.motions.push_back({0, 0, motion.intervals.front().delay, motion.cycles, false});
            for (const auto& color : definition.colors) {
                state.colors.push_back({0, color.start.value_or(state_.runners[runner.id].color)});
                if (color.start && runner.kind == RunnerKind::image) state_.runners[runner.id].color = *color.start;
            }
            state_.transformations.push_back(std::move(state));
        }
    }
    return frames;
}

void SimulationWorld::advance_transformations() {
    for (auto& runner : state_.runners) runner.velocity = {};
    for (auto& active : state_.transformations) {
        const auto& definition = transformations_.at(active.definition);
        auto& runner = state_.runners.at(active.runner);
        for (std::size_t index = 0; index < definition.motions.size(); ++index) {
            const auto delta = advance_motion(definition.motions[index], active.motions[index]);
            runner.position = runner.position + delta; runner.velocity = runner.velocity + delta;
        }
        for (std::size_t index = 0; index < definition.colors.size(); ++index) {
            const auto& color = definition.colors[index]; auto& state = active.colors[index];
            if (state.frame >= color.frames) continue;
            const auto fraction = static_cast<float>(++state.frame) / static_cast<float>(color.frames);
            if (level_.runners[active.runner].kind != RunnerKind::image) continue;
            for (std::size_t channel = 0; channel < runner.color.size(); ++channel)
                runner.color[channel] = std::lerp(state.start[channel], color.finish[channel], fraction);
        }
    }
    for (auto& primitive : state_.primitives) {
        const auto delta = state_.runners.at(primitive.runner).velocity;
        if (delta.x != 0 || delta.y != 0) translate_move(primitive.skeleton, primitive.playback, delta);
    }
    std::erase_if(state_.transformations, [&](const auto& active) {
        const auto& definition = transformations_[active.definition];
        for (std::size_t index = 0; index < active.colors.size(); ++index)
            if (active.colors[index].frame < definition.colors[index].frames) return false;
        return std::ranges::all_of(active.motions, [](const auto& motion) { return motion.complete; });
    });
}

}