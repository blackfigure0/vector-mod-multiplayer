#include "assets.hpp"
#include "rules_loader.hpp"
#include "animation/skeleton_loader.hpp"

#include <json.hpp>

#include <fstream>
#include <iterator>
#include <set>
#include <stdexcept>

namespace multiplayer::simulation {
namespace {

Vector3 vector(const nlohmann::json& value) {
    if (!value.is_array() || value.size() != 3) throw std::invalid_argument("Invalid asset vector");
    Vector3 result{value.at(0).get<float>(), value.at(1).get<float>(), value.at(2).get<float>()};
    if (!finite(result)) throw std::invalid_argument("Non-finite asset vector");
    return result;
}

AnimationClip read_clip(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary | std::ios::ate);
    if (!input) throw std::runtime_error("Cannot open animation: " + path.string());
    const auto length = input.tellg();
    if (length <= 0 || length > 64 * 1024 * 1024) throw std::invalid_argument("Invalid animation file size");
    std::vector<std::byte> bytes(static_cast<std::size_t>(length));
    input.seekg(0);
    if (!input.read(reinterpret_cast<char*>(bytes.data()), length)) throw std::runtime_error("Cannot read animation");
    return decode_animation(bytes);
}

NodeDefinition read_node(const nlohmann::json& value) {
    NodeDefinition node;
    node.name = value.at("name"); node.position = vector(value.at("position"));
    node.mass = value.at("mass"); node.attenuation = value.at("attenuation");
    node.fixed = value.at("fixed"); node.cloth = value.at("cloth"); node.collidable = value.at("collidable");
    const auto type = value.at("type").get<std::string>();
    if (type == "Node") node.type = NodeType::physical;
    else if (type == "MacroNode") node.type = NodeType::macro;
    else if (type == "CenterOfMass") node.type = NodeType::center_of_mass;
    else throw std::invalid_argument("Unsupported skeleton node type: " + type);
    return node;
}

}

SkeletonDefinition decode_skeleton(const nlohmann::json& encoded) {
    SkeletonDefinition skeleton;
    for (const auto& value : encoded.at("nodes")) {
        auto node = read_node(value);
        for (const auto& term : value.at("macro"))
            node.macro.push_back({term.at("node").get<NodeId>(), term.at("coefficient").get<float>()});
        skeleton.nodes.push_back(std::move(node));
    }
    for (const auto& value : encoded.at("edges"))
        skeleton.edges.push_back({value.at("first").get<NodeId>(), value.at("second").get<NodeId>(),
                                        value.at("length").get<float>(), value.at("collidable").get<bool>()});
    skeleton.validate();
    return skeleton;
}

SimulationAssets load_simulation_assets(const std::filesystem::path& catalog,
                                      const std::filesystem::path& animation_directory) {
    std::ifstream input(catalog);
    if (!input) throw std::runtime_error("Cannot open simulation catalog: " + catalog.string());
    const auto document = nlohmann::json::parse(input);
    if (document.at("schema") != 1) throw std::invalid_argument("Unsupported simulation catalog schema");
    SimulationAssets assets;
    assets.skeleton = decode_skeleton(document.at("skeleton"));
    for (const auto& value : document.at("moves")) {
        MoveDefinition move;
        move.name = value.at("name");
        move.file_name = value.at("file_name");
        const std::filesystem::path file(move.file_name);
        if (file.empty() || file.has_parent_path() || file.extension() != ".bin")
            throw std::invalid_argument("Invalid animation asset name");
        move.pivot_node = value.at("pivot_node");
        assets.skeleton.require(move.pivot_node);
        move.first_frame = value.at("first_frame");
        move.end_frame = value.at("end_frame");
        move.middle_frames = value.at("middle_frames");
        move.type = value.at("type");
        move.binding = value.at("binding");
        move.mirror = value.at("mirror");
        move.velocity = vector(value.at("velocity"));
        move.gravity = vector(value.at("gravity"));
        if (!assets.clips.contains(move.file_name))
            assets.clips.emplace(move.file_name, read_clip(animation_directory / file));
        if (!assets.moves.emplace(move.name, move).second) throw std::invalid_argument("Duplicate simulation move");
    }
    if (assets.moves.empty()) throw std::invalid_argument("Empty simulation movement catalog");
    assets.rules = compile_movement_rules(document);
    if (const auto parts = document.find("render_parts"); parts != document.end())
        for (const auto& [name, encoded] : parts->items()) {
            SkeletonPart part;
            for (const auto& value : encoded.at("nodes")) {
                NamedNodeDefinition node; node.node = read_node(value);
                for (const auto& term : value.at("macro")) node.macro.emplace_back(term.at("node").get<std::string>(), term.at("coefficient").get<float>());
                part.nodes.push_back(std::move(node));
            }
            for (const auto& value : encoded.at("edges")) part.edges.push_back({value.at("first").get<std::string>(),
                value.at("second").get<std::string>(), value.at("length").get<float>(), value.at("collidable").get<bool>()});
            assets.render_parts.emplace(name, std::move(part));
        }
    if (const auto messages = document.find("messages"); messages != document.end())
        assets.messages = messages->get<decltype(assets.messages)>();
    return assets;
}

}