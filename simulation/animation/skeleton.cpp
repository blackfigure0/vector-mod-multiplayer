#include "skeleton.hpp"

#include <set>
#include <stdexcept>

namespace multiplayer::simulation {

SkeletonDefinition compose_skeleton(const SkeletonDefinition& base, std::span<const SkeletonPart* const> parts) {
    auto result = base;
    for (const auto* part : parts) {
        if (!part) throw std::invalid_argument("Missing render skeleton part");
        for (const auto& source : part->nodes) {
            if (result.find(source.node.name)) throw std::invalid_argument("Duplicate render skeleton node: " + source.node.name);
            auto node = source.node;
            for (const auto& [name, coefficient] : source.macro) node.macro.push_back({result.require(name), coefficient});
            result.nodes.push_back(std::move(node));
        }
        for (const auto& edge : part->edges)
            result.edges.push_back({result.require(edge.first), result.require(edge.second), edge.length, edge.collidable});
    }
    result.validate();
    return result;
}

std::optional<NodeId> SkeletonDefinition::find(std::string_view name) const {
    for (NodeId i = 0; i < nodes.size(); ++i)
        if (nodes[i].name == name) return i;
    return std::nullopt;
}

NodeId SkeletonDefinition::require(std::string_view name) const {
    if (const auto id = find(name)) return *id;
    throw std::invalid_argument("Missing skeleton node: " + std::string(name));
}

void SkeletonDefinition::validate() const {
    if (nodes.empty() || nodes.size() > 4096) throw std::invalid_argument("Invalid skeleton size");
    std::set<std::string> names;
    for (NodeId i = 0; i < nodes.size(); ++i) {
        const auto& node = nodes[i];
        if (node.name.empty() || !names.insert(node.name).second || !finite(node.position) ||
            !std::isfinite(node.mass) || node.mass < 0 || !std::isfinite(node.attenuation) ||
            node.attenuation < 0 || node.attenuation > 1)
            throw std::invalid_argument("Invalid skeleton node definition");
        for (const auto term : node.macro)
            if (term.node >= i || !std::isfinite(term.coefficient))
                throw std::invalid_argument("Invalid skeleton macro dependency");
    }
    for (const auto& edge : edges) {
        if (edge.first >= nodes.size() || edge.second >= nodes.size() || edge.first == edge.second ||
            !std::isfinite(edge.length) || edge.length <= 0 ||
            nodes[edge.first].mass + nodes[edge.second].mass <= 0)
            throw std::invalid_argument("Invalid skeleton edge definition");
    }
}

void validate_skeleton(const SkeletonDefinition& definition, const SkeletonState& state) {
    if (state.nodes.size() != definition.nodes.size()) throw std::invalid_argument("Skeleton state size mismatch");
    for (const auto& node : state.nodes)
        if (!finite(node.current) || !finite(node.previous)) throw std::invalid_argument("Non-finite skeleton state");
}

SkeletonState create_skeleton(const SkeletonDefinition& definition) {
    definition.validate();
    SkeletonState state;
    for (const auto& node : definition.nodes) state.nodes.push_back({node.position, node.position});
    update_macro_nodes(definition, state);
    return state;
}

namespace {

bool movable(const NodeDefinition& node, bool ragdoll) {
    return !node.fixed && (node.cloth || ragdoll);
}

NodeState integrate_node(NodeState sample, const NodeDefinition& node, float acceleration) {
    const auto travel = sample.current - sample.previous;
    const auto drift = node.cloth ? travel * (1.f - node.attenuation) : travel;
    auto predicted = sample.current + drift;
    predicted.y += acceleration;
    return {predicted, sample.current};
}

void constrain_pair(const SkeletonDefinition& rig, SkeletonState& body, const EdgeDefinition& link) {
    const auto& a = rig.nodes[link.first];
    const auto& b = rig.nodes[link.second];
    if (!(body.ragdoll || a.cloth || b.cloth)) return;
    const auto start = body.nodes[link.first].current;
    const auto finish = body.nodes[link.second].current;
    const float separation = length(start - finish);
    if (!separation) throw std::domain_error("Collapsed skeleton constraint");
    const auto origin = (start * a.mass + finish * b.mass) * (1.f / (a.mass + b.mass));
    const auto ratio = link.length / separation;
    for (const auto id : {link.first, link.second}) {
        const auto& node = rig.nodes[id];
        if (node.type != NodeType::physical || !movable(node, body.ragdoll)) continue;
        auto& position = body.nodes[id].current;
        position = origin + (position - origin) * ratio;
    }
}

void follow_ragdoll(const SkeletonDefinition& rig, SkeletonState& body) {
    constexpr Vector3 offset{-1, -1, 0};
    const auto& pivot = body.nodes[rig.require("NPivot")];
    const NodeState tracked{pivot.current + offset, pivot.previous + offset};
    for (NodeId id = 0; id < rig.nodes.size(); ++id) {
        const auto& name = rig.nodes[id].name;
        if (name == "COM" || name == "Camera" || name == "DetectorH" || name == "DetectorV")
            body.nodes[id] = tracked;
    }
}

}

void step_node_physics(const SkeletonDefinition& definition, SkeletonState& state, float slow_mode) {
    validate_skeleton(definition, state);
    if (!std::isfinite(slow_mode) || slow_mode <= 0) throw std::invalid_argument("Invalid physics slow mode");
    const float acceleration = .4f / slow_mode;
    auto sample = state.nodes.begin();
    for (const auto& node : definition.nodes) {
        if (movable(node, state.ragdoll)) *sample = integrate_node(*sample, node, acceleration);
        ++sample;
    }
    for (const auto& link : definition.edges) constrain_pair(definition, state, link);
    if (state.ragdoll) follow_ragdoll(definition, state);
    validate_skeleton(definition, state);
}

void update_macro_nodes(const SkeletonDefinition& definition, SkeletonState& state) {
    validate_skeleton(definition, state);
    for (NodeId i = 0; i < definition.nodes.size(); ++i) {
        const auto& node = definition.nodes[i];
        if (node.type != NodeType::macro) continue;
        NodeState result;
        for (const auto term : node.macro) {
            result.current = result.current + state.nodes[term.node].current * term.coefficient;
            result.previous = result.previous + state.nodes[term.node].previous * term.coefficient;
        }
        state.nodes[i] = result;
    }
    validate_skeleton(definition, state);
}

void position_skeleton(const SkeletonDefinition& definition, SkeletonState& state, Vector3 position, std::string_view pivot) {
    validate_skeleton(definition, state);
    if (!finite(position)) throw std::invalid_argument("Invalid skeleton position");
    const auto anchor = definition.require(pivot);
    const auto current_shift = position - state.nodes[anchor].current;
    const auto previous_shift = position - state.nodes[anchor].previous;
    for (auto& node : state.nodes) {
        node.current = node.current + current_shift;
        node.previous = node.previous + previous_shift;
    }
}

}