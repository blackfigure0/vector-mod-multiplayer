#include "level_data.hpp"
#include "animation/skeleton_loader.hpp"

#include <json.hpp>

#include <charconv>
#include <fstream>
#include <stdexcept>

namespace multiplayer::simulation {
namespace {

AuthoredElement decode(const nlohmann::json& encoded) {
    AuthoredElement element;
    element.tag = encoded.at("tag");
    for (const auto& [key, value] : encoded.at("attributes").items()) element.attributes.emplace(key, value.get<std::string>());
    for (const auto& child : encoded.at("children")) element.children.push_back(decode(child));
    return element;
}

RunnerKind runner_kind(std::string_view tag) {
    if (tag == "Platform") return RunnerKind::platform;
    if (tag == "Trapezoid") return RunnerKind::trapezoid;
    if (tag == "Trigger") return RunnerKind::trigger;
    if (tag == "Area") return RunnerKind::area;
    if (tag == "Spawn") return RunnerKind::spawn;
    if (tag == "Model") return RunnerKind::model;
    if (tag == "Item") return RunnerKind::item;
    if (tag == "Image") return RunnerKind::image;
    if (tag == "Camera") return RunnerKind::camera;
    if (tag == "Animation") return RunnerKind::animation;
    if (tag == "Particle") return RunnerKind::particle;
    throw std::invalid_argument("Unsupported level runner: " + std::string(tag));
}

}

const AuthoredElement* AuthoredElement::child(std::string_view name) const {
    for (const auto& element : children) if (element.tag == name) return &element;
    return nullptr;
}

std::string AuthoredElement::text(std::string_view name, std::string fallback) const {
    const auto found = attributes.find(std::string(name));
    return found == attributes.end() ? fallback : found->second;
}

float AuthoredElement::number(std::string_view name, float fallback) const {
    const auto value = text(name);
    if (value.empty()) return fallback;
    float number{};
    const auto result = std::from_chars(value.data(), value.data() + value.size(), number);
    if (result.ec != std::errc{} || result.ptr != value.data() + value.size() || !std::isfinite(number))
        throw std::invalid_argument("Invalid authored numeric attribute: " + std::string(name));
    return number;
}

int AuthoredElement::integer(std::string_view name, int fallback) const {
    const auto value = text(name);
    if (value.empty()) return fallback;
    int number{};
    const auto result = std::from_chars(value.data(), value.data() + value.size(), number);
    if (result.ec != std::errc{} || result.ptr != value.data() + value.size())
        throw std::invalid_argument("Invalid authored integer attribute: " + std::string(name));
    return number;
}

QuadGeometry initial_runner_geometry(const LevelRunnerDefinition& runner) {
    const auto width = runner.authored.number("Width");
    const auto height = runner.authored.number("Height");
    return runner.kind == RunnerKind::trapezoid
        ? trapezoid_geometry(runner.position, width, height, runner.authored.number("Height1"))
        : rectangle_geometry(runner.position, width, height);
}

LevelAssets load_level_assets(const std::filesystem::path& path) {
    std::ifstream input(path);
    if (!input) throw std::runtime_error("Cannot open level simulation data: " + path.string());
    const auto document = nlohmann::json::parse(input);
    if (document.at("schema") != 1) throw std::invalid_argument("Unsupported simulation level schema");
    LevelAssets assets;
    assets.level = document.at("level");
    assets.coin_budget = document.value("coin_budget", 50);
    if (assets.coin_budget < 0 || assets.coin_budget > 1'000'000) throw std::invalid_argument("Invalid level coin budget");
    for (const auto& encoded : document.at("objects")) {
        LevelObjectDefinition object;
        object.id = encoded.at("id");
        if (object.id != assets.objects.size()) throw std::invalid_argument("Non-contiguous level object identity");
        if (!encoded.at("parent").is_null()) object.parent = encoded.at("parent").get<std::uint32_t>();
        if (object.parent && *object.parent >= object.id) throw std::invalid_argument("Invalid level object parent");
        object.name = encoded.at("name");
        object.children = encoded.at("children").get<std::vector<std::uint32_t>>();
        for (const auto& properties : encoded.at("properties")) object.properties.push_back(decode(properties));
        assets.objects.push_back(std::move(object));
    }
    for (const auto& object : assets.objects)
        for (const auto child : object.children)
            if (child >= assets.objects.size() || assets.objects[child].parent != object.id)
                throw std::invalid_argument("Invalid level object child");
    for (const auto& encoded : document.at("runners")) {
        LevelRunnerDefinition runner;
        runner.id = encoded.at("id");
        runner.object = encoded.at("object");
        if (runner.id != assets.runners.size() || runner.object >= assets.objects.size())
            throw std::invalid_argument("Invalid level runner identity");
        runner.authored = decode(encoded);
        if (encoded.contains("compiled_trigger")) runner.trigger_program = decode(encoded.at("compiled_trigger"));
        runner.kind = runner_kind(runner.authored.tag);
        runner.name = runner.authored.text("Name", runner.authored.text("ClassName"));
        const auto& position = encoded.at("position");
        runner.position = {position.at(0).get<float>(), position.at(1).get<float>(), position.at(2).get<float>()};
        runner.factor = encoded.at("factor");
        if (!finite(runner.position) || !std::isfinite(runner.factor)) throw std::invalid_argument("Invalid level runner position");
        assets.runners.push_back(std::move(runner));
    }
    for (const auto& model : document.at("models")) {
        AuthoredElement value;
        value.tag = "Model";
        for (const auto& [key, entry] : model.items()) value.attributes.emplace(key, entry.get<std::string>());
        assets.models.push_back(std::move(value));
    }
    assets.quad_order = document.at("quad_order").get<std::vector<EntityId>>();
    for (const auto id : assets.quad_order)
        if (id >= assets.runners.size()) throw std::invalid_argument("Invalid quad order identity");
    if (document.contains("native_order")) {
        assets.native_order = document.at("native_order").get<std::vector<EntityId>>();
        if (assets.native_order.size() != assets.runners.size()) throw std::invalid_argument("Incomplete native runner order");
        std::vector<bool> assigned(assets.runners.size());
        for (const auto id : assets.native_order) {
            if (id >= assigned.size() || assigned[id]) throw std::invalid_argument("Invalid native runner order identity");
            assigned[id] = true;
        }
    }
    for (const auto& [name, encoded] : document.at("primitive_skeletons").items())
        assets.primitive_skeletons.emplace(name, decode_skeleton(encoded));
    return assets;
}

}