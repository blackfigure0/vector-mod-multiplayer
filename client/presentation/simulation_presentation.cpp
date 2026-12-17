#include "simulation_presentation.hpp"
#include "protocol/protocol.hpp"
#include <vmod/debug_session.hpp>

#include <algorithm>
#include <cmath>
#include <charconv>
#include <cstring>
#include <set>
#include <stdexcept>

namespace multiplayer {
namespace {

using namespace simulation;

std::size_t point(std::span<const vmod_simulation_point> points, std::string_view name) {
    for (std::size_t index = 0; index < points.size(); ++index) if (name == points[index].name) return index;
    throw std::invalid_argument("Native model is missing simulation node: " + std::string(name));
}

Vector3 position(const float* coordinates) { return {coordinates[0], coordinates[1], coordinates[2]}; }

uint32_t scene_state(WorldOutcome outcome) {
    return outcome == WorldOutcome::won ? VMOD_SCENE_FINISHED : outcome == WorldOutcome::running ? VMOD_SCENE_PLAYING : VMOD_SCENE_DEAD;
}

std::string simulation_sound(const WorldPresentationNotice& event) {
    std::vector<std::string_view> names;
    std::string_view source(event.notice.text);
    for (;;) {
        const auto divider = source.find('|');
        const auto name = source.substr(0, divider);
        if (!name.empty()) names.push_back(name);
        if (divider == source.npos) break;
        source.remove_prefix(divider + 1);
    }
    if (names.empty()) throw std::runtime_error("Authoritative sound has no file name");
    std::string file(names[event.sequence % names.size()]);
    if (!file.ends_with(".wav")) file += ".wav";
    if (file.size() >= sizeof(vmod_simulation_effect::sound)) throw std::runtime_error("Authoritative sound file name exceeds SDK capacity");
    return file;
}

}

vmod_simulation_actor simulation_actor_state(const SimulationContent& content, const WorldState& world, ActorId controlled) {
    const auto& movement = world.actors.at(controlled - 1).movement;
    const auto state = describe_actor(content.assets, movement);
    return {(state.active ? VMOD_CONTACT_ACTIVE : 0u)
        | (state.blocked || world.control.paused ? VMOD_CONTACT_BLOCKED : 0u)
        | (state.protected_frame ? VMOD_CONTACT_PROTECTED : 0u) | (state.cutscene ? VMOD_CONTACT_CUTSCENE : 0u),
        static_cast<uint32_t>(state.run_window), state.direction, current_move_frame(movement.playback),
        static_cast<uint32_t>(movement.playback.buffer_cursor), static_cast<uint32_t>(movement.playback.buffer.size())};
}

SkeletonDefinition simulation_render_skeleton(const SimulationContent& content, unsigned body, unsigned layers) {
    constexpr std::string_view bodies[]{"1.xml", "hunter.xml", "helper.xml", "revolution_girl.xml", "infected.xml"};
    constexpr std::pair<unsigned, std::string_view> additions[]{{VMOD_MODEL_CAP, "GEAR_CAP.xml"}, {VMOD_MODEL_SHIRT, "shirt.xml"},
        {VMOD_MODEL_SHORTS, "GEAR_SHORTS.xml"}, {VMOD_MODEL_SCARF, "GEAR_SCARF.xml"}, {VMOD_MODEL_TAIL, "tail.xml"}, {VMOD_MODEL_LAYER_2, "2.xml"}};
    if (body >= std::size(bodies)) throw std::invalid_argument("Unsupported simulation render body");
    if (body == VMOD_MODEL_HELPER) {
        layers |= VMOD_MODEL_CAP;
        if (!(layers & VMOD_MODEL_LAYER_2)) layers |= VMOD_MODEL_SHIRT;
    } else if (body == VMOD_MODEL_GIRL) layers |= VMOD_MODEL_TAIL;
    std::vector<const SkeletonPart*> parts;
    const auto add = [&](std::string_view name) {
        const auto found = content.assets.render_parts.find(std::string(name));
        if (found == content.assets.render_parts.end()) throw std::invalid_argument("Missing simulation render data: " + std::string(name));
        parts.push_back(&found->second);
    };
    add(bodies[body]);
    for (const auto& [mask, name] : additions) if (layers & mask) add(name);
    auto definition = compose_skeleton(content.assets.skeleton, parts);
    if (definition.nodes.size() > VMOD_SCENE_POINTS) throw std::invalid_argument("Simulation render model exceeds SDK capacity");
    return definition;
}

SkeletonDefinition simulation_render_skeleton(const SimulationContent& content, unsigned body, unsigned layers,
                                             unsigned appearance, std::span<const std::string> names) {
    const auto matches = [&](const SkeletonDefinition& definition) {
        return std::ranges::all_of(names, [&](const auto& name) { return definition.find(name).has_value(); });
    };
    auto preferred = simulation_render_skeleton(content, body, layers);
    if (matches(preferred)) return preferred;
    const auto outfit = [&](unsigned code) { return simulation_render_skeleton(content, code & 3u, code & ~3u); };
    if (valid_appearance(appearance)) {
        auto source = outfit(appearance);
        if (matches(source)) return source;
    }
    for (unsigned code = 0; code < 128; ++code) if (valid_appearance(code)) {
        auto candidate = outfit(code);
        if (matches(candidate)) return candidate;
    }
    auto infected = simulation_render_skeleton(content, VMOD_MODEL_INFECTED, 0);
    if (matches(infected)) return infected;
    throw std::runtime_error("Native mesh does not match any supported authoritative render model");
}

std::vector<HudLabel> simulation_messages(const SimulationContent& content, const WorldState& world,
                                        float width, float height, std::string_view language) {
    std::vector<HudLabel> labels;
    const auto ticks = world.tick - world.control.paused_ticks;
    const auto scale = hud_scale(width, height);
    for (const auto& event : world.presentation) {
        const auto& notice = event.notice;
        if (notice.kind != WorldNoticeKind::message) continue;
        const auto parameter = [&](const char* name, std::string fallback) {
            const auto found = notice.parameters.find(name); return found == notice.parameters.end() ? fallback : found->second;
        };
        const auto appear = parameter("AppearStyle", "None"), disappear = parameter("DisappearStyle", "None");
        const auto duration = [](std::string_view style) -> unsigned {
            if (style == "None") return 0;
            if (style == "Fade") return 30;
            throw std::runtime_error("Unsupported authoritative message style: " + std::string(style));
        };
        const auto fade_in = duration(appear), fade_out = duration(disappear);
        const auto hold = static_cast<unsigned>(std::clamp(notice.value, 0, 360000));
        const auto age = ticks - event.tick;
        const auto total = hold + fade_in + fade_out;
        if (age >= total) continue;
        const auto source = content.assets.messages.find(notice.text);
        if (source == content.assets.messages.end()) throw std::runtime_error("Missing original authoritative message text: " + notice.text);
        const auto translated = source->second.find(std::string(language));
        const auto english = source->second.find("eng");
        if (translated == source->second.end() && english == source->second.end()) throw std::runtime_error("Authoritative message has no language fallback");
        const auto encoded = parameter("Color", "#FFFFFFFF");
        uint32_t rgba{};
        const auto parsed = encoded.size() == 9 && encoded[0] == '#'
            ? std::from_chars(encoded.data() + 1, encoded.data() + 9, rgba, 16) : std::from_chars_result{};
        if (encoded.size() != 9 || encoded[0] != '#' || parsed.ec != std::errc{} || parsed.ptr != encoded.data() + 9)
            throw std::runtime_error("Invalid authoritative message color");
        HudColor color{static_cast<float>((rgba >> 24) & 255) / 255, static_cast<float>((rgba >> 16) & 255) / 255,
            static_cast<float>((rgba >> 8) & 255) / 255, static_cast<float>(rgba & 255) / 255};
        if (fade_in && age < fade_in) color[3] *= static_cast<float>(age) / fade_in;
        if (fade_out && age > fade_in + hold) color[3] *= static_cast<float>(total - age) / fade_out;
        if (color[3] > 0) labels.push_back({translated == source->second.end() ? english->second : translated->second,
            width * .5f, height * .5f + 180.f * scale, 90.f * scale, color, .5f, .5f, width * .9f});
    }
    return labels;
}

std::vector<vmod_hunter_effect> simulation_electricity(const SimulationContent& content, const WorldState& confirmed,
                                                    const WorldState& presented, bool show_catch) {
    std::map<ActorId, const WorldPresentationNotice*> charges, captures;
    for (const auto& event : confirmed.presentation) {
        const auto& notice = event.notice;
        if (notice.kind != WorldNoticeKind::effect || !notice.actor || notice.value <= 0) continue;
        if (notice.text == "taser-charge") charges[*notice.actor] = &event;
        else if (notice.text == "taser-stop" || notice.text == "taser-capture") charges.erase(*notice.actor);
        if (notice.text == "taser-capture" || notice.text == "arrest") captures[static_cast<ActorId>(notice.value)] = &event;
    }
    std::vector<vmod_hunter_effect> effects;
    const auto ticks = confirmed.tick - confirmed.control.paused_ticks;
    const auto append = [&](ActorId actor, const WorldPresentationNotice& event, bool charge) {
        const auto age = static_cast<float>(ticks - event.tick) / simulation_tick_rate;
        if ((!charge && (age >= .96f || !show_catch)) || actor == 0 || actor > presented.actors.size()) return;
        if (effects.size() >= VMOD_HUNTER_EFFECT_LIMIT) throw std::runtime_error("Authoritative NPC effects exceed SDK capacity");
        vmod_hunter_effect effect{};
        effect.actor = UINT16_MAX - actor; effect.epoch = 1;
        effect.event = static_cast<uint32_t>((event.sequence - 1) % UINT32_MAX) + 1;
        effect.kind = charge ? VMOD_HUNTER_CHARGE : VMOD_HUNTER_CATCH; effect.age = age;
        effect.flags = VMOD_HUNTER_EFFECT_SOUND;
        const auto& nodes = presented.actors[actor - 1].movement.skeleton.nodes;
        const auto pivot = nodes.at(content.assets.skeleton.require("NPivot")).current;
        effect.origin[0] = pivot.x; effect.origin[1] = pivot.y;
        constexpr std::array hands{"NKnuckles_1", "NKnuckles_2"};
        constexpr std::array body{"NNeck", "NPivot", "NKnee_1", "NKnee_2", "NElbow_1", "NElbow_2"};
        const auto bones = charge ? std::span<const char* const>(hands) : std::span<const char* const>(body);
        for (std::size_t index = 0; index < bones.size(); ++index) {
            const auto node = nodes.at(content.assets.skeleton.require(bones[index])).current;
            effect.points[index][0] = node.x; effect.points[index][1] = node.y;
        }
        effects.push_back(effect);
    };
    for (const auto& [actor, event] : charges) append(actor, *event, true);
    for (const auto& [actor, event] : captures) append(actor, *event, false);
    return effects;
}

const SkeletonState& SimulationPresentation::body(const Model& model, const WorldState& world) const {
    return model.actor ? world.actors.at(*model.actor - 1).movement.skeleton : world.primitives.at(*model.primitive).skeleton;
}

bool SimulationPresentation::visible(const Model& model, const WorldState& world) const {
    if (model.cosmetic && model.cosmetic->struck) return model.cosmetic->visible;
    return model.actor ? world.actors.at(*model.actor - 1).visible : world.primitives.at(*model.primitive).visible;
}

void SimulationPresentation::bind(const vmod_scene_frame& frame, const SimulationWorld& world, unsigned local_body, unsigned local_layers,
                                  unsigned appearance) {
    if (!vmod::supports(&api_, VMOD_CAP_SIMULATED_SCENE | VMOD_CAP_SIMULATED_RUNNERS | VMOD_CAP_SIMULATED_RESULT | VMOD_CAP_SIMULATED_EFFECTS | VMOD_CAP_SIMULATED_ACTOR_STATE | VMOD_CAP_SIMULATED_MODEL_POINTS | VMOD_CAP_PREDICTED_ITEM_EFFECTS)
        || !api_.get_simulation_model || !api_.set_simulation_scene || !api_.get_simulation_runner)
        throw std::runtime_error("This server requires a client with shared simulation support");
    const bool continuing = generation_ == frame.generation;
    std::map<std::uint32_t, std::size_t> primitive_bindings;
    std::map<std::uint32_t, std::map<std::string, Vector3>> positions;
    std::map<std::uint32_t, float> depths;
    std::map<std::uint32_t, std::pair<WorldPrimitive, std::set<std::string>>> cosmetics;
    const auto camera = camera_previous_ * (1.f - last_fraction_) + camera_current_ * last_fraction_ + camera_correction_;
    const auto previous_time = previous_presentation_;
    auto old_runners = runners_;
    if (continuing) for (const auto& model : models_) {
        if (model->cosmetic) cosmetics.emplace(model->entity, std::pair{*model->cosmetic, model->cosmetic_moves});
        if (model->primitive) primitive_bindings.emplace(model->entity, *model->primitive);
        depths.emplace(model->entity, model->depth);
        const auto sampled = model->rig->sample(model->cosmetic ? static_cast<float>(cosmetic_fraction_) : last_fraction_);
        for (std::size_t point = 0; point < model->points.size(); ++point) {
            const auto node = model->points[point];
            positions[model->entity].emplace(model->names[point], sampled[node] + model->correction[node]);
        }
    }
    if (continuing) { models_.clear(); poses_.clear(); runners_.clear(); runner_poses_.clear(); }
    else if (reset() != VMOD_OK) throw std::runtime_error("Could not release previous simulated scene");
    std::set<std::size_t> assigned_primitives;
    std::set<ActorId> assigned_actors;
    const auto& state = world.state();
    std::string name(frame.level, std::find(std::begin(frame.level), std::end(frame.level), '\0'));
    for (auto& character : name) if (character >= 'A' && character <= 'Z') character += 'a' - 'A';
    const auto* level = content_.find(name + "|player");
    if (!level) throw std::runtime_error("Native scene is outside the authoritative map pool");
    level_ = level;
    auto entity = std::make_unique<vmod_simulation_model>();
    std::vector<vmod_simulation_point> points(VMOD_SIMULATION_POINTS);
    for (uint32_t index = 0; index < VMOD_SIMULATION_MODEL_LIMIT; ++index) {
        const auto status = api_.get_simulation_model(api_.context, frame.generation, index, entity.get(), points.data(), VMOD_SIMULATION_POINTS);
        if (status == VMOD_NOT_FOUND) break;
        if (status != VMOD_OK || entity->generation != frame.generation || !entity->point_count || entity->point_count > VMOD_SIMULATION_POINTS)
            throw std::runtime_error("Vector could not expose a complete simulation model layout: status=" + std::to_string(status));
        const auto model_points = std::span(points).first(entity->point_count);
        auto binding = std::make_unique<Model>(); binding->entity = entity->id;
        if (entity->kind == VMOD_SIMULATION_HUMAN) {
            const auto actor = std::ranges::find_if(state.actors, [&](const auto& actor) { return actor.movement.name == entity->name; });
            if (actor == state.actors.end() || !assigned_actors.insert(actor->movement.id).second)
                throw std::runtime_error("Native actor identity does not match the authoritative level");
            binding->actor = actor->movement.id;
            unsigned body = local_body, layers = local_layers;
            if (*binding->actor != world.controlled_actor()) {
                auto skin = level->models.at(*binding->actor - 1).text("Skins");
                skin = skin.substr(0, skin.find('|'));
                for (auto& ch : skin) if (ch >= 'A' && ch <= 'Z') ch += 'a' - 'A';
                if (skin == "hunter") body = VMOD_MODEL_HUNTER;
                else if (skin == "helper") body = VMOD_MODEL_HELPER;
                else if (skin == "revolution_girl") body = VMOD_MODEL_GIRL;
                else if (skin.empty()) body = VMOD_MODEL_RUNNER;
                else throw std::runtime_error("Unsupported authoritative NPC render recipe: " + skin);
                layers = 0;
            }
            std::vector<std::string> names;
            for (const auto& node : model_points) names.emplace_back(node.name);
            auto render = *binding->actor == world.controlled_actor()
                ? simulation_render_skeleton(content_, body, layers, appearance, names)
                : simulation_render_skeleton(content_, body, layers);
            binding->rig = std::make_unique<PresentationRig>(content_.assets.skeleton, std::move(render), actor->movement.skeleton);
        } else {
            const auto origin = position(model_points[point(model_points, "NPivot")].position);
            std::optional<EntityId> authored_runner;
            if (!level->native_order.empty()) {
                if (!vmod::supports(&api_, VMOD_CAP_SIMULATED_MODEL_RUNNERS) || !api_.get_simulation_model_runner)
                    throw std::runtime_error("This scene requires native model-runner identity support");
                uint32_t native{};
                if (api_.get_simulation_model_runner(api_.context, frame.generation, entity->id, &native) != VMOD_OK
                    || !native || native > level->native_order.size())
                    throw std::runtime_error("Native primitive is missing its level-runner identity");
                authored_runner = level->native_order[native - 1];
                if (*authored_runner >= level->runners.size() || level->runners[*authored_runner].kind != RunnerKind::model)
                    throw std::runtime_error("Native primitive belongs to a different level-runner kind");
            }
            for (std::size_t candidate = 0; candidate < state.primitives.size(); ++candidate) {
                const auto& primitive = state.primitives[candidate];
                const auto& definition = level->primitive_skeletons.at(level->runners[primitive.runner].name);
                const auto source = level->runners[primitive.runner].position;
                const auto saved = primitive_bindings.find(entity->id);
                const bool matches = authored_runner ? primitive.runner == *authored_runner
                    : saved != primitive_bindings.end() ? candidate == saved->second
                    : std::abs(source.x - origin.x) <= .05f && std::abs(source.y - origin.y) <= .05f;
                if (!matches || assigned_primitives.contains(candidate)) continue;
                if (binding->primitive) throw std::runtime_error("Ambiguous native primitive identity");
                binding->primitive = candidate;
                if (level->runners[primitive.runner].authored.integer("Type") != 0) binding->cosmetic = primitive;
                if (const auto saved = cosmetics.find(entity->id); saved != cosmetics.end()) {
                    binding->cosmetic = saved->second.first; binding->cosmetic_moves = saved->second.second;
                }
                binding->rig = std::make_unique<PresentationRig>(definition, definition,
                    binding->cosmetic ? binding->cosmetic->skeleton : primitive.skeleton);
            }
            if (!binding->primitive) throw std::runtime_error("Native primitive is missing from the simulation level");
            assigned_primitives.insert(*binding->primitive);
        }
        binding->names = std::make_unique<char[][65]>(entity->point_count);
        binding->current = std::make_unique<float[][3]>(entity->point_count);
        binding->previous = std::make_unique<float[][3]>(entity->point_count);
        for (uint32_t node = 0; node < entity->point_count; ++node) {
            binding->points.push_back(binding->rig->definition().require(model_points[node].name));
            std::memcpy(binding->names[node], model_points[node].name, sizeof(binding->names[node]));
        }
        binding->correction.resize(binding->rig->current().size());
        binding->depth = model_points[point(model_points, "NPivot")].position[2] - binding->rig->current()[binding->rig->definition().require("NPivot")].z;
        if (const auto depth = depths.find(entity->id); depth != depths.end()) binding->depth = depth->second;
        if (const auto before = positions.find(entity->id); before != positions.end()) {
            for (std::size_t point = 0; point < binding->points.size(); ++point) {
                const auto saved = before->second.find(binding->names[point]);
                if (saved != before->second.end()) {
                    const auto node = binding->points[point];
                    binding->correction[node] = saved->second - binding->rig->current()[node];
                }
            }
        }
        models_.push_back(std::move(binding));
    }
    if (assigned_actors.size() != state.actors.size() || assigned_primitives.size() != state.primitives.size())
        throw std::runtime_error("Native scene model count does not match the authoritative level");
    std::vector<vmod_simulation_runner> native_runners;
    for (std::size_t index = 0; index < level->runners.size(); ++index) {
        vmod_simulation_runner native{};
        const auto status = api_.get_simulation_runner(api_.context, frame.generation, static_cast<uint32_t>(index), &native);
        if (status != VMOD_OK || native.generation != frame.generation || native.id != index + 1)
            throw std::runtime_error("Vector could not expose a complete simulation runner layout");
        native_runners.push_back(native);
    }
    vmod_simulation_runner extra{};
    if (native_runners.size() < VMOD_SIMULATION_RUNNER_LIMIT
        && api_.get_simulation_runner(api_.context, frame.generation, static_cast<uint32_t>(native_runners.size()), &extra) != VMOD_NOT_FOUND)
        throw std::runtime_error("Native level contains unexpected simulation runners");
    std::set<uint32_t> assigned_runners;
    std::vector<const vmod_simulation_runner*> ordered_runners;
    if (!level->native_order.empty()) {
        if (level->native_order.size() != native_runners.size()) throw std::runtime_error("Incomplete native runner order");
        ordered_runners.resize(native_runners.size());
        for (std::size_t native = 0; native < native_runners.size(); ++native) {
            const auto canonical = level->native_order[native];
            if (canonical >= ordered_runners.size() || ordered_runners[canonical]) throw std::runtime_error("Invalid native runner order identity");
            ordered_runners[canonical] = &native_runners[native];
        }
    }
    for (std::size_t index = 0; index < level->runners.size(); ++index) {
        const auto& definition = level->runners[index];
        const vmod_simulation_runner* match{};
        for (const auto& native : native_runners) {
            if (!ordered_runners.empty() && &native != ordered_runners[index]) continue;
            if (native.kind != static_cast<uint32_t>(definition.kind) + 1
                || !std::isfinite(native.position[0]) || !std::isfinite(native.position[1])
                || std::abs(native.position[0] - definition.position.x) > .05
                || std::abs(native.position[1] - definition.position.y) > .05) continue;
            if (match) throw std::runtime_error("Native level runner identity is ambiguous at index " + std::to_string(index));
            match = &native;
        }
        if (!match || !assigned_runners.insert(match->id).second)
            throw std::runtime_error("Native level runner identity differs from simulation at index " + std::to_string(index));
        Runner binding; binding.entity = match->id; binding.previous = binding.current = state.runners.at(index).position;
        if (continuing && index < old_runners.size()) {
            const auto& old = old_runners[index];
            binding.correction = old.previous * (1.f - last_fraction_) + old.current * last_fraction_ + old.correction - binding.current;
        }
        runners_.push_back(binding);
    }
    generation_ = frame.generation;
    controlled_ = world.controlled_actor();
    camera_previous_ = camera_current_ = state.camera.current;
    camera_correction_ = continuing ? camera - camera_current_ : Vector3{};
    previous_presentation_ = continuing ? previous_time : 0;
}

void SimulationPresentation::advance(const WorldState& world) {
    if (world.control.paused) return;
    observe_cosmetics(world);
    for (auto& model : models_) if (!model->cosmetic) model->rig->advance(body(*model, world));
    for (std::size_t index = 0; index < runners_.size(); ++index) {
        auto& runner = runners_[index]; runner.previous = runner.current; runner.current = world.runners.at(index).position;
    }
    camera_previous_ = camera_current_; camera_current_ = world.camera.current;
}

void SimulationPresentation::correct(const WorldState& world) {
    for (auto& model : models_) {
        if (model->cosmetic) continue;
        const auto before = model->rig->sample(last_fraction_); model->rig->correct(body(*model, world));
        const auto after = model->rig->sample(last_fraction_);
        for (std::size_t node = 0; node < before.size(); ++node) model->correction[node] = model->correction[node] + before[node] - after[node];
    }
    camera_correction_ = camera_correction_ + (camera_current_ - world.camera.current) * last_fraction_;
    camera_current_ = world.camera.current;
    for (std::size_t index = 0; index < runners_.size(); ++index) {
        auto& runner = runners_[index];
        const auto before = runner.previous * (1.f - last_fraction_) + runner.current * last_fraction_ + runner.correction;
        runner.previous = runner.current = world.runners.at(index).position; runner.correction = before - runner.current;
    }
}

uint64_t SimulationPresentation::next_effect_sequence() {
    if (effect_sequence_ == UINT64_MAX) throw std::runtime_error("Local effect sequence exhausted");
    return ++effect_sequence_;
}

void SimulationPresentation::observe_cosmetics(const WorldState& world, bool own_world) {
    if (!level_ || world.runners.size() != level_->runners.size()) return;
    for (const auto& primitive : world.primitives) {
        if (!primitive.struck) continue;
        for (auto& model : models_) {
            if (!model->primitive || model->cosmetic || world.primitives[*model->primitive].runner != primitive.runner) continue;
            model->cosmetic = primitive;
            model->rig->correct(primitive.skeleton);
            std::ranges::fill(model->correction, Vector3{});
        }
    }
    for (std::size_t index = 0; index < world.runners.size(); ++index) {
        const auto& state = world.runners[index];
        if (!state.effect_sequence) continue;
        const auto& definition = level_->runners[index];
        if (definition.kind != RunnerKind::animation && definition.kind != RunnerKind::particle) continue;
        const auto bird = definition.kind == RunnerKind::animation && definition.authored.text("ClassName").starts_with("p_birds");
        if (!own_world && !bird) continue;
        auto& effect = local_effects_[static_cast<EntityId>(index)];
        if ((bird && effect.sequence) || state.effect_sequence <= effect.observed_sequence) continue;
        effect.sequence = next_effect_sequence(); effect.observed_sequence = state.effect_sequence; effect.pending = true;
        if (bird) shared_effect_objects_.insert(definition.object);
    }
    for (const auto& event : world.presentation) {
        if (event.notice.kind == WorldNoticeKind::sound && own_world) {
            const auto one_shot = event.notice.runner && level_->runners[*event.notice.runner].kind == RunnerKind::model;
            SoundKey key{event.notice.actor, event.notice.runner, event.notice.text, one_shot ? 0 : event.tick};
            const auto [sound, inserted] = local_sounds_.try_emplace(std::move(key));
            if (inserted && world.tick - world.control.paused_ticks - event.tick <= 15) {
                sound->second.playback.sequence = next_effect_sequence(); sound->second.playback.pending = true;
                sound->second.file = simulation_sound(event);
            }
        }
        if (event.notice.kind != WorldNoticeKind::primitive_animation || !event.notice.runner) continue;
        for (auto& model : models_) {
            if (!model->cosmetic || model->cosmetic->runner != *event.notice.runner
                || !model->cosmetic_moves.insert(event.notice.text).second) continue;
            if (event.tick == 0 && model->cosmetic->playback.playing) continue;
            const auto& definition = level_->primitive_skeletons.at(level_->runners[model->cosmetic->runner].name);
            const auto& move = content_.assets.moves.at(event.notice.text);
            start_move(definition, model->cosmetic->skeleton, model->cosmetic->playback, move,
                content_.assets.clips.at(move.file_name), false,
                event.notice.value < 0 ? std::nullopt : std::optional<unsigned>(static_cast<unsigned>(event.notice.value)));
            model->rig->correct(model->cosmetic->skeleton);
        }
    }
}

void SimulationPresentation::advance_cosmetics(double elapsed, const WorldState& world) {
    cosmetic_fraction_ += elapsed * 60.;
    const auto steps = static_cast<unsigned>(cosmetic_fraction_);
    cosmetic_fraction_ -= steps;
    for (unsigned step = 0; step < steps; ++step) for (auto& model : models_) {
        if (!model->cosmetic) continue;
        auto& primitive = *model->cosmetic;
        const auto& definition = level_->primitive_skeletons.at(level_->runners[primitive.runner].name);
        advance_primitive_debris(*level_, world.runners, primitive);
        if (primitive.playback.playing)
            step_move(definition, primitive.skeleton, primitive.playback, content_.assets.moves.at(primitive.playback.move));
        model->rig->advance(primitive.skeleton);
    }
}

vmod_status SimulationPresentation::present(std::uint64_t sequence, const WorldState& world, float fraction, double seconds,
                                          const WorldState* confirmed, bool hide_actors) {
    if (!generation_) return VMOD_NOT_FOUND;
    last_fraction_ = fraction;
    const auto elapsed = previous_presentation_ > 0 ? std::clamp(seconds - previous_presentation_, 0., .25) : 0.;
    const auto decay = static_cast<float>(std::exp(-elapsed / .055)); previous_presentation_ = seconds;
    if (!world.control.paused) effect_time_ += elapsed;
    observe_cosmetics(world);
    if (confirmed) observe_cosmetics(*confirmed);
    advance_cosmetics(world.control.paused ? 0. : elapsed, world);
    poses_.clear();
    for (auto& model : models_) {
        const auto sampled = model->rig->sample(model->cosmetic ? static_cast<float>(cosmetic_fraction_) : fraction);
        for (auto& offset : model->correction) offset = offset * decay;
        for (std::size_t point = 0; point < model->points.size(); ++point) {
            const auto node = model->points[point];
            const auto current = sampled[node] + model->correction[node];
            const auto previous = model->rig->previous()[node] + model->correction[node];
            const float coordinates[]{current.x, current.y, current.z + model->depth};
            const float history[]{previous.x, previous.y, previous.z + model->depth};
            std::ranges::copy(coordinates, model->current[point]); std::ranges::copy(history, model->previous[point]);
        }
        poses_.push_back({model->entity, static_cast<uint32_t>(model->points.size()), model->names.get(), model->current.get(), model->previous.get(), (!hide_actors || !model->actor) && visible(*model, world) ? 1u : 0u});
    }
    camera_correction_ = camera_correction_ * decay;
    const auto camera = camera_previous_ * (1.f - fraction) + camera_current_ * fraction + camera_correction_;
    vmod_simulation_scene frame{};
    frame.size = sizeof(frame); frame.generation = generation_; frame.sequence = sequence;
    frame.elapsed_ticks = static_cast<uint32_t>(world.tick - world.control.paused_ticks); frame.state = scene_state(world.outcome);
    frame.actor_state_present = 1; frame.actor = simulation_actor_state(content_, world, controlled_);
    if (confirmed) {
        frame.confirmed_state = scene_state(confirmed->outcome);
        frame.confirmed_ticks = static_cast<uint32_t>(confirmed->tick - confirmed->control.paused_ticks);
        frame.confirmed_outcome_delay = confirmed->outcome_delay;
    }
    const auto& controlled = world.actors.at(controlled_ - 1).movement;
    if (controlled.playback.move.size() >= sizeof(frame.animation)) return VMOD_INVALID_ARGUMENT;
    std::memcpy(frame.animation, controlled.playback.move.data(), controlled.playback.move.size());
    frame.model_count = static_cast<uint32_t>(poses_.size()); frame.models = poses_.data();
    runner_poses_.clear();
    for (std::size_t index = 0; index < runners_.size(); ++index) {
        auto& runner = runners_[index]; runner.correction = runner.correction * decay;
        const auto position = runner.previous * (1.f - fraction) + runner.current * fraction + runner.correction;
        const auto& state = world.runners.at(index);
        const auto collected = confirmed && confirmed->actors.at(controlled_ - 1).collected_items.contains(static_cast<EntityId>(index));
        const auto predicted_pickup = world.actors.at(controlled_ - 1).collected_items.contains(static_cast<EntityId>(index));
        const auto trick = confirmed && confirmed->actors.at(controlled_ - 1).collected_tricks.contains(static_cast<EntityId>(index));
        const auto& definition = level_->runners.at(index);
        const auto& active_areas = world.actors.at(controlled_ - 1).movement.active_areas;
        const auto trick_active = definition.kind == RunnerKind::area && definition.authored.text("Type") == "Trick"
            && state.enabled && state.active && std::ranges::find(active_areas, static_cast<EntityId>(index)) != active_areas.end();
        const auto shared_image_hidden = definition.kind == RunnerKind::image && definition.authored.integer("Type") == 2
            && shared_effect_objects_.contains(definition.object);
        const auto flags = (state.enabled && state.active && !shared_image_hidden ? VMOD_SIMULATION_RUNNER_VISIBLE : 0u)
            | (collected ? VMOD_SIMULATION_ITEM_CONFIRMED : 0u) | (trick ? VMOD_SIMULATION_TRICK_CONFIRMED : 0u)
            | (predicted_pickup ? VMOD_SIMULATION_ITEM_PREDICTED : 0u)
            | (trick_active ? VMOD_SIMULATION_TRICK_ACTIVE : 0u);
        vmod_simulation_runner_pose pose{}; pose.runner = runner.entity; pose.flags = flags;
        pose.position[0] = position.x; pose.position[1] = position.y; std::ranges::copy(state.color, pose.color);
        runner_poses_.push_back(pose);
    }
    frame.runner_count = static_cast<uint32_t>(runner_poses_.size()); frame.runners = runner_poses_.data();
    effects_.clear();
    for (auto& [runner, effect] : local_effects_) {
        if (effect.pending) { effect.started = effect_time_; effect.pending = false; }
        effects_.push_back({effect.sequence, runners_.at(runner).entity,
            static_cast<uint32_t>(std::min(std::max(0., effect_time_ - effect.started) * 60., static_cast<double>(UINT32_MAX))), {}});
    }
    for (auto& [key, sound] : local_sounds_) {
        auto& playback = sound.playback;
        if (!playback.sequence) continue;
        if (playback.pending) { playback.started = effect_time_; playback.pending = false; }
        const auto age = std::max(0., effect_time_ - playback.started) * 60.;
        if (age > 15) continue;
        vmod_simulation_effect effect{}; effect.sequence = playback.sequence; effect.age_ticks = static_cast<uint32_t>(age);
        std::ranges::copy(sound.file, effect.sound); effects_.push_back(effect);
    }
    std::ranges::sort(effects_, {}, &vmod_simulation_effect::sequence);
    frame.effect_count = static_cast<uint32_t>(effects_.size()); frame.effects = effects_.data();
    frame.camera[0] = camera.x; frame.camera[1] = camera.y; frame.camera[2] = camera.z; frame.zoom = world.camera.zoom;
    const auto status = api_.set_simulation_scene(api_.context, &frame);
    if (status != VMOD_OK) {
        static vmod::DebugSession debug("simulation");
        debug.emit("presentation_rejected", {{"status", status}, {"generation", generation_},
            {"models", frame.model_count}, {"runners", frame.runner_count}, {"effects", frame.effect_count},
            {"tick", frame.elapsed_ticks}, {"confirmed_ticks", frame.confirmed_ticks},
            {"state", frame.state}, {"confirmed_state", frame.confirmed_state},
            {"camera", frame.camera}, {"zoom", frame.zoom}});
    }
    return status;
}

vmod_status SimulationPresentation::reset() {
    if (generation_) {
        const auto status = api_.set_simulation_scene(api_.context, nullptr);
        if (status != VMOD_OK) return status;
    }
    models_.clear(); poses_.clear(); runners_.clear(); runner_poses_.clear(); effects_.clear(); generation_ = 0; previous_presentation_ = 0;
    cosmetic_fraction_ = 0; level_ = nullptr;
    local_effects_.clear(); local_sounds_.clear(); shared_effect_objects_.clear(); effect_sequence_ = 0; effect_time_ = 0;
    return VMOD_OK;
}

}