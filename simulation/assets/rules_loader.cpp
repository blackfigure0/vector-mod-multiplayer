#include "rules_loader.hpp"

#include <charconv>
#include <cmath>
#include <stdexcept>

namespace multiplayer::simulation {
namespace {

using Json = nlohmann::json;

std::string attribute(const Json& node, std::string_view name, std::string fallback = {}) {
    const auto& attributes = node.at("attributes");
    const auto found = attributes.find(std::string(name));
    return found == attributes.end() ? fallback : found->get<std::string>();
}

float number(const Json& node, std::string_view name, float fallback = 0) {
    const auto value = attribute(node, name);
    if (value.empty()) return fallback;
    float result{};
    const auto parsed = std::from_chars(value.data(), value.data() + value.size(), result);
    if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size() || !std::isfinite(result))
        throw std::invalid_argument("Invalid movement numeric attribute: " + std::string(name));
    return result;
}

int integer(const Json& node, std::string_view name, int fallback = 0) {
    const auto value = attribute(node, name);
    if (value.empty()) return fallback;
    int result{};
    const auto parsed = std::from_chars(value.data(), value.data() + value.size(), result);
    if (parsed.ec != std::errc{} || parsed.ptr != value.data() + value.size())
        throw std::invalid_argument("Invalid movement integer attribute: " + std::string(name));
    return result;
}

std::vector<std::string> split(std::string_view text) {
    std::vector<std::string> result;
    while (!text.empty()) {
        const auto separator = text.find('|');
        const auto part = text.substr(0, separator);
        if (!part.empty()) result.emplace_back(part);
        if (separator == text.npos) break;
        text.remove_prefix(separator + 1);
    }
    return result;
}

std::vector<int> integers(const Json& node, std::string_view name) {
    std::vector<int> result;
    for (const auto& value : split(attribute(node, name))) {
        int parsed{};
        const auto end = std::from_chars(value.data(), value.data() + value.size(), parsed);
        if (end.ec != std::errc{} || end.ptr != value.data() + value.size()) throw std::invalid_argument("Invalid movement list");
        result.push_back(parsed);
    }
    return result;
}

std::optional<bool> optional_bool(const Json& node, std::string_view name) {
    if (!node.at("attributes").contains(std::string(name))) return std::nullopt;
    return integer(node, name) > 0;
}

Reaction reaction(const Json& node) {
    Reaction result;
    result.move = node.at("tag");
    result.first_frame = integer(node, "FirstFrame");
    result.priority = integer(node, "Priority");
    result.corner_cling = integer(node, "CornerCling") > 0;
    result.corner_horizontal = integer(node, "CornerClingH", -1);
    result.corner_vertical = integer(node, "CornerClingV", -1);
    result.reverse = integer(node, "Reverse") > 0;
    result.on_area_exit = integer(node, "OnEndTrigger") > 0;
    result.safe = optional_bool(node, "Safe");
    result.safe_horizontal = optional_bool(node, "SafeH");
    result.safe_vertical = optional_bool(node, "SafeV");
    result.inside_horizontal = optional_bool(node, "InsideH");
    result.inside_vertical = optional_bool(node, "InsideV");
    result.sides = integers(node, "Sides");
    result.slopes_horizontal = integers(node, "SlopeH");
    result.slopes_vertical = integers(node, "SlopeV");
    result.reset_nodes = split(attribute(node, "NodesWI"));
    result.trigger_name = attribute(node, "AreaName", attribute(node, "TriggerName"));
    result.pivot_node = attribute(node, "PivotNode");
    for (const auto& child : node.at("children")) {
        const auto type = attribute(child, "Type");
        DeltaConstraint constraint;
        if (type == "H") constraint.source = DeltaSource::horizontal;
        else if (type == "V") constraint.source = DeltaSource::vertical;
        else if (type == "C") constraint.source = DeltaSource::collision;
        else continue;
        const auto tag = child.at("tag").get<std::string>();
        if (tag == "Width") constraint.metric = DeltaMetric::width;
        else if (tag == "Height") constraint.metric = DeltaMetric::height;
        else if (tag == "DeltaX") constraint.metric = DeltaMetric::x;
        else if (tag == "DeltaY") constraint.metric = DeltaMetric::y;
        else if (tag == "VelosityX") constraint.metric = DeltaMetric::velocity_x;
        else if (tag == "VelosityY") constraint.metric = DeltaMetric::velocity_y;
        else throw std::invalid_argument("Unsupported reaction condition: " + tag);
        constraint.corner = integer(child, "Corner", -1);
        if (child.at("attributes").contains("Min")) constraint.minimum = number(child, "Min");
        if (child.at("attributes").contains("Max")) constraint.maximum = number(child, "Max");
        result.conditions.push_back(constraint);
    }
    return result;
}

struct RuleCompiler {
    std::map<std::string, Json> event_groups;
    std::map<std::string, std::vector<ReactionId>> reaction_groups;
    RuleCatalog result;

    ReactionId add_reaction(const Json& node) {
        const auto id = static_cast<ReactionId>(result.reactions.size());
        result.reactions.push_back(reaction(node));
        return id;
    }

    void append_events(MovementInterval& interval, const Json& node) {
        for (const auto& child : node.at("children")) {
            const auto tag = child.at("tag").get<std::string>();
            if (tag == "Reactions" || tag == "Sound") {
                result.diagnostics.push_back("Inactive direct interval child, matching the original loader: " + tag);
                continue;
            }
            interval.events.push_back(event(child));
        }
    }

    MovementEventRule event(const Json& node) {
        MovementEventRule rule;
        const auto tag = node.at("tag").get<std::string>();
        if (tag == "Keys") {
            rule.event = MovementEvent::key;
            rule.key = parse_action_key(attribute(node, "Key"));
            if (rule.key == ActionKey::none) result.diagnostics.push_back("Inactive Keys event without a recognized Key");
        }
        else if (tag == "OnEnd") rule.event = MovementEvent::end;
        else if (tag == "OnFrame") { rule.event = MovementEvent::frame; rule.frame = integer(node, "Frame"); }
        else if (tag == "DetectorH") rule.event = MovementEvent::horizontal_detector;
        else if (tag == "DetectorV") rule.event = MovementEvent::vertical_detector;
        else if (tag == "OnCollision") { rule.event = MovementEvent::collision; rule.collision_types = integers(node, "Types"); }
        else if (tag == "OnArea" || tag == "OnTrigger") rule.event = MovementEvent::area;
        else throw std::invalid_argument("Unsupported movement event: " + tag);
        rule.detector_event = integer(node, "Type");
        for (const auto& child : node.at("children")) {
            const auto child_tag = child.at("tag").get<std::string>();
            if (child_tag == "Reactions")
                for (const auto& item : child.at("children")) rule.reactions.push_back(add_reaction(item));
            else if (child_tag == "Sound") rule.sounds.push_back(attribute(child, "Name"));
        }
        if (rule.event == MovementEvent::key || rule.event == MovementEvent::end ||
            rule.event == MovementEvent::horizontal_detector || rule.event == MovementEvent::vertical_detector) {
            for (const auto& group : split(attribute(node, "Groups"))) {
                const auto found = reaction_groups.find(group);
                if (found == reaction_groups.end()) throw std::invalid_argument("Missing movement reaction group: " + group);
                rule.reactions.insert(rule.reactions.end(), found->second.begin(), found->second.end());
            }
        }
        return rule;
    }

    MovementInterval interval(const Json& node) {
        MovementInterval interval;
        interval.first = integer(node, "Start");
        interval.last = integer(node, "End");
        interval.safe = integer(node, "Safe") > 0;
        interval.locked = integer(node, "Lock") > 0;
        interval.action = node.at("attributes").contains("Action");
        interval.safe_horizontal = optional_bool(node, "SafeH");
        interval.safe_vertical = optional_bool(node, "SafeV");
        interval.bound_horizontal = integer(node, "ConditionlessPlatformBoundH") > 0;
        interval.bound_vertical = integer(node, "ConditionlessPlatformBoundV") > 0;
        interval.bound_collision = integer(node, "ConditionlessPlatformBoundC") > 0;
        interval.unbound_axes = {number(node, "NoPlatformBoundX"), number(node, "NoPlatformBoundY"), 0};
        if (node.at("attributes").contains("LT") && node.at("attributes").contains("RB")) {
            const auto left = split(attribute(node, "LT"));
            const auto right = split(attribute(node, "RB"));
            if (left.size() != 2 || right.size() != 2) throw std::invalid_argument("Invalid movement collision bounds");
            const auto parse = [](const std::string& value) {
                float number{};
                const auto result = std::from_chars(value.data(), value.data() + value.size(), number);
                if (result.ec != std::errc{} || result.ptr != value.data() + value.size() || !std::isfinite(number))
                    throw std::invalid_argument("Invalid movement collision bound");
                return number;
            };
            const auto x = parse(left[0]), y = parse(left[1]);
            interval.collision_bounds = Bounds{x, y, parse(right[0]) - x, parse(right[1]) - y};
        }
        append_events(interval, node);
        for (const auto& name : split(attribute(node, "Groups"))) {
            if (name == "RunGroup") interval.run_group = true;
            const auto found = event_groups.find(name);
            if (found == event_groups.end()) throw std::invalid_argument("Missing movement event group: " + name);
            append_events(interval, found->second);
        }
        return interval;
    }
};

}

RuleCatalog compile_movement_rules(const Json& document) {
    RuleCompiler compiler;
    for (const auto& group : document.at("event_groups").at("children"))
        compiler.event_groups.emplace(attribute(group, "Name"), group);
    for (const auto& group : document.at("reaction_groups").at("children")) {
        auto& reactions = compiler.reaction_groups[attribute(group, "Name")];
        for (const auto& item : group.at("children")) reactions.push_back(compiler.add_reaction(item));
    }
    for (const auto& move : document.at("moves")) {
        const auto& raw = move.at("rules");
        MoveRules rules;
        rules.detector_horizontal = number(raw, "DeltaDetectorH");
        rules.detector_vertical = number(raw, "DeltaDetectorV");
        rules.auto_horizontal = number(raw, "AutoPositionDetectorH", -1);
        rules.auto_vertical = number(raw, "AutoPositionDetectorV", -1);
        rules.landing_horizontal = number(raw, "LandingPositionDetectorH", -1);
        rules.landing_vertical = number(raw, "LandingPositionDetectorV", -1);
        rules.platform_anticipation_frames = static_cast<int>(number(raw, "PlatformAnticipationFrames"));
        for (const auto& child : raw.at("children"))
            if (child.at("tag") == "Interval") rules.intervals.push_back(compiler.interval(child));
        compiler.result.moves.emplace(move.at("name").get<std::string>(), std::move(rules));
    }
    return std::move(compiler.result);
}

}