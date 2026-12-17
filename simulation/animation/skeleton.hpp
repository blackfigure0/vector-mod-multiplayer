#pragma once

#include "vector_math.hpp"

#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace multiplayer::simulation {

using NodeId = std::uint32_t;

enum class NodeType { physical, macro, center_of_mass };

struct MacroTerm {
    NodeId node{};
    float coefficient{};
};

struct NodeDefinition {
    std::string name;
    Vector3 position;
    float mass{};
    float attenuation{};
    NodeType type{NodeType::physical};
    bool fixed{};
    bool cloth{};
    bool collidable{};
    std::vector<MacroTerm> macro;
};

struct EdgeDefinition {
    NodeId first{}, second{};
    float length{};
    bool collidable{};
};

struct SkeletonDefinition {
    std::vector<NodeDefinition> nodes;
    std::vector<EdgeDefinition> edges;
    std::optional<NodeId> find(std::string_view name) const;
    NodeId require(std::string_view name) const;
    void validate() const;
};

struct NamedNodeDefinition {
    NodeDefinition node;
    std::vector<std::pair<std::string, float>> macro;
};

struct NamedEdgeDefinition {
    std::string first, second;
    float length{};
    bool collidable{};
};

struct SkeletonPart {
    std::vector<NamedNodeDefinition> nodes;
    std::vector<NamedEdgeDefinition> edges;
};

SkeletonDefinition compose_skeleton(const SkeletonDefinition& base, std::span<const SkeletonPart* const> parts);

struct NodeState {
    Vector3 current, previous;
    bool operator==(const NodeState&) const = default;
};

struct SkeletonState {
    std::vector<NodeState> nodes;
    bool ragdoll{};
    bool operator==(const SkeletonState&) const = default;
};

SkeletonState create_skeleton(const SkeletonDefinition& definition);
void validate_skeleton(const SkeletonDefinition& definition, const SkeletonState& state);
void step_node_physics(const SkeletonDefinition& definition, SkeletonState& state, float slow_mode = 1.f);
void update_macro_nodes(const SkeletonDefinition& definition, SkeletonState& state);
void position_skeleton(const SkeletonDefinition& definition, SkeletonState& state, Vector3 position,
                       std::string_view pivot = "NPivot");

}