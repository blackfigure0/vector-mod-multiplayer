#include "world_checkpoint.hpp"

#include <bit>
#include <cmath>
#include <limits>
#include <stdexcept>
#include <tuple>
#include <type_traits>

namespace multiplayer::simulation {
namespace {

#define SIMULATION_STATE_MEMBERS(Type, ...) \
    template<class T> requires std::is_same_v<std::remove_const_t<T>, Type> \
    auto members(T& s) { return std::tie(__VA_ARGS__); }

SIMULATION_STATE_MEMBERS(Vector3, s.x, s.y, s.z)
SIMULATION_STATE_MEMBERS(Segment, s.start, s.end)
SIMULATION_STATE_MEMBERS(NodeState, s.current, s.previous)
SIMULATION_STATE_MEMBERS(SkeletonState, s.nodes, s.ragdoll)
SIMULATION_STATE_MEMBERS(MovePlaybackState, s.move, s.frames, s.buffer, s.target_path, s.velocities,
    s.frame_cursor, s.buffer_cursor, s.first_frame, s.animation_frame, s.middle_frames, s.previous_type,
    s.pivot, s.direction, s.playing, s.sample_fraction)
SIMULATION_STATE_MEMBERS(InputBuffer, s.key, s.age)
SIMULATION_STATE_MEMBERS(SimulationRandom, s.state)
SIMULATION_STATE_MEMBERS(DetectorState, s.current, s.previous, s.perpendicular, s.delta, s.platform, s.memberships, s.safe)
SIMULATION_STATE_MEMBERS(PlatformMembership, s.platform, s.detector)
SIMULATION_STATE_MEMBERS(RunnerState, s.position, s.velocity, s.scale, s.width, s.height, s.right_height,
    s.color, s.effect_sequence, s.effect_tick, s.enabled, s.expanded, s.active)
SIMULATION_STATE_MEMBERS(ActorMovementState, s.id, s.name, s.skeleton, s.playback, s.input, s.horizontal,
    s.vertical, s.belongs, s.active_areas, s.bound_platform, s.playing_reaction, s.delayed_reaction,
    s.platform_speed, s.old_platform_speed, s.quad_velocity, s.previous_quad_velocity, s.old_frame,
    s.death_ticks, s.slope_slowdown, s.run_multiplier, s.ai, s.new_frame, s.dead, s.enabled, s.allow_tricks, s.allow_input, s.script_input)
SIMULATION_STATE_MEMBERS(ScriptVariable, s.scalar, s.formula)
SIMULATION_STATE_MEMBERS(ScriptProgress, s.action, s.children, s.cursor, s.elapsed, s.duration, s.initialized, s.complete)
SIMULATION_STATE_MEMBERS(ScriptJob, s.trigger, s.actions, s.cursor)
SIMULATION_STATE_MEMBERS(TriggerState, s.variables, s.watched_values, s.line_sides, s.timer, s.visible)
SIMULATION_STATE_MEMBERS(WorldActor, s.movement, s.active_triggers, s.collected_items, s.collected_tricks, s.taser_timers,
    s.release_tick, s.coins, s.bonuses, s.tricks, s.visible)
SIMULATION_STATE_MEMBERS(WorldPrimitive, s.runner, s.skeleton, s.playback, s.requested_move, s.requested_frame,
    s.lifetime, s.struck, s.visible)
SIMULATION_STATE_MEMBERS(WorldCamera, s.current, s.previous, s.target_current, s.target_previous,
    s.follow, s.zoom, s.fluency, s.max_speed)
SIMULATION_STATE_MEMBERS(TransformationMotionState, s.interval, s.step, s.delay, s.remaining_cycles, s.complete)
SIMULATION_STATE_MEMBERS(TransformationState, s.definition, s.runner, s.motions, s.colors)
SIMULATION_STATE_MEMBERS(TransformationState::Color, s.frame, s.start)
SIMULATION_STATE_MEMBERS(WorldControlState, s.speed_bonus, s.speed_from, s.speed_target, s.speed_applied, s.speed_transition_tick,
    s.paused_ticks, s.crouch_started, s.crouch_ready, s.crouch_animation, s.crouch_direction, s.crouch_enabled, s.crouching, s.paused,
    s.exit_closed, s.escaped, s.door_impact, s.exit_tick)
SIMULATION_STATE_MEMBERS(WorldNotice, s.tick, s.kind, s.actor, s.runner, s.text, s.value, s.parameters)
SIMULATION_STATE_MEMBERS(WorldPresentationNotice, s.sequence, s.tick, s.notice)
SIMULATION_STATE_MEMBERS(WorldState, s.tick, s.missed_wall_jump, s.wall_input, s.presentation_sequence, s.presentation, s.control, s.random, s.runners, s.actors, s.primitives, s.triggers,
    s.arrest_targets, s.pending_jobs, s.delayed_jobs, s.transformations, s.camera, s.outcome, s.outcome_actor, s.outcome_delay)

#undef SIMULATION_STATE_MEMBERS

class StateWriter {
public:
    std::vector<std::uint8_t> bytes;

    void operator()(bool value) { (*this)(static_cast<std::uint8_t>(value)); }
    void operator()(float value) {
        if (!std::isfinite(value)) throw std::invalid_argument("Non-finite world checkpoint value");
        (*this)(std::bit_cast<std::uint32_t>(value));
    }
    template<class T> requires (std::is_integral_v<T> && !std::is_same_v<T, bool>)
    void operator()(T value) {
        const auto bits = static_cast<std::uint64_t>(value);
        const auto width = sizeof(T) == 1 ? 1u : sizeof(T) <= 4 ? 4u : 8u;
        if (bytes.size() + width > maximum_world_checkpoint_bytes) throw std::invalid_argument("World checkpoint too large");
        for (unsigned i = 0; i < width; ++i) bytes.push_back(static_cast<std::uint8_t>(bits >> (i * 8)));
    }
    template<class T> requires std::is_enum_v<T>
    void operator()(T value) { (*this)(static_cast<std::uint32_t>(value)); }
    void operator()(const std::string& value) {
        if (value.size() > 16384) throw std::invalid_argument("Checkpoint string too long");
        count(value.size());
        bytes.insert(bytes.end(), value.begin(), value.end());
    }
    template<class T> void operator()(const std::optional<T>& value) {
        (*this)(value.has_value());
        if (value) (*this)(*value);
    }
    template<class... T> void operator()(const std::variant<T...>& value) {
        (*this)(static_cast<std::uint8_t>(value.index()));
        std::visit([&](const auto& scalar) { (*this)(scalar); }, value);
    }
    template<class T> requires requires (const T& value) { value.begin(); value.size(); }
    void operator()(const T& values) {
        count(values.size());
        for (const auto& value : values) {
            if constexpr (requires { value.first; value.second; }) { (*this)(value.first); (*this)(value.second); }
            else (*this)(value);
        }
    }
    template<class T> requires requires (const T& value) { members(value); }
    void operator()(const T& value) { std::apply([&](const auto&... field) { ((*this)(field), ...); }, members(value)); }

private:
    void count(std::size_t value) {
        if (value > 100'002) throw std::invalid_argument("World checkpoint collection too large");
        (*this)(static_cast<std::uint32_t>(value));
    }
};

class StateReader {
public:
    explicit StateReader(std::span<const std::uint8_t> bytes) : bytes_(bytes) {}
    bool done() const { return cursor_ == bytes_.size(); }

    void operator()(bool& value) {
        std::uint8_t bits{}; (*this)(bits);
        if (bits > 1) throw std::invalid_argument("Invalid checkpoint boolean");
        value = bits != 0;
    }
    void operator()(float& value) {
        std::uint32_t bits{}; (*this)(bits); value = std::bit_cast<float>(bits);
        if (!std::isfinite(value)) throw std::invalid_argument("Non-finite checkpoint value");
    }
    template<class T> requires (std::is_integral_v<T> && !std::is_same_v<T, bool>)
    void operator()(T& value) {
        const auto width = sizeof(T) == 1 ? 1u : sizeof(T) <= 4 ? 4u : 8u;
        if (width > bytes_.size() - cursor_) throw std::invalid_argument("Truncated world checkpoint");
        std::uint64_t bits{};
        for (unsigned i = 0; i < width; ++i) bits |= static_cast<std::uint64_t>(bytes_[cursor_++]) << (i * 8);
        if constexpr (std::is_signed_v<T>) value = std::bit_cast<T>(static_cast<std::make_unsigned_t<T>>(bits));
        else value = static_cast<T>(bits);
    }
    template<class T> requires std::is_enum_v<T>
    void operator()(T& value) { std::uint32_t bits{}; (*this)(bits); value = static_cast<T>(bits); }
    void operator()(std::string& value) {
        const auto size = count();
        if (size > 16384 || size > bytes_.size() - cursor_) throw std::invalid_argument("Invalid checkpoint string");
        value.assign(reinterpret_cast<const char*>(bytes_.data() + cursor_), size); cursor_ += size;
    }
    template<class T> void operator()(std::optional<T>& value) {
        bool present{}; (*this)(present);
        if (present) { value.emplace(); (*this)(*value); } else value.reset();
    }
    void operator()(ScriptScalar& value) {
        std::uint8_t kind{}; (*this)(kind);
        if (kind == 0) { std::int32_t scalar{}; (*this)(scalar); value = scalar; }
        else if (kind == 1) { float scalar{}; (*this)(scalar); value = scalar; }
        else if (kind == 2) { std::string scalar; (*this)(scalar); value = std::move(scalar); }
        else throw std::invalid_argument("Invalid checkpoint scalar type");
    }
    template<class T, std::size_t Size> void operator()(std::array<T, Size>& values) {
        if (count() != Size) throw std::invalid_argument("Invalid fixed checkpoint array size");
        for (auto& value : values) (*this)(value);
    }
    template<class T> requires requires (T& value) { value.begin(); value.size(); typename T::value_type; }
    void operator()(T& values) {
        const auto size = count();
        values.clear();
        if constexpr (requires { values.reserve(size); }) values.reserve(size);
        for (std::uint32_t i = 0; i < size; ++i) {
            if constexpr (requires { typename T::mapped_type; }) {
                typename T::key_type key; typename T::mapped_type value;
                (*this)(key); (*this)(value);
                if (!values.emplace(std::move(key), std::move(value)).second) throw std::invalid_argument("Duplicate checkpoint key");
            } else {
                typename T::value_type value; (*this)(value);
                if constexpr (requires { values.push_back(std::move(value)); }) values.push_back(std::move(value));
                else if (!values.insert(std::move(value)).second) throw std::invalid_argument("Duplicate checkpoint member");
            }
        }
    }
    template<class T> requires requires (T& value) { members(value); }
    void operator()(T& value) {
        if (++depth_ > 64) throw std::invalid_argument("World checkpoint nesting limit exceeded");
        std::apply([&](auto&... field) { ((*this)(field), ...); }, members(value));
        --depth_;
    }

private:
    std::span<const std::uint8_t> bytes_;
    std::size_t cursor_{};
    unsigned depth_{};
    std::uint32_t count() {
        std::uint32_t value{}; (*this)(value);
        if (value > 100'002 || value > bytes_.size() - cursor_) throw std::invalid_argument("Invalid checkpoint collection size");
        return value;
    }
};

std::uint8_t difference(std::span<const std::uint8_t> current, std::span<const std::uint8_t> baseline, std::size_t index) {
    return current[index] ^ (index < baseline.size() ? baseline[index] : 0);
}

}

std::vector<std::uint8_t> save_world_checkpoint(const WorldState& state) {
    StateWriter writer;
    writer(std::uint32_t{0x36535756});
    writer(state);
    if (writer.bytes.size() > maximum_world_checkpoint_bytes) throw std::invalid_argument("World checkpoint too large");
    return std::move(writer.bytes);
}

WorldState read_world_checkpoint(std::span<const std::uint8_t> bytes) {
    if (bytes.size() > maximum_world_checkpoint_bytes) throw std::invalid_argument("World checkpoint too large");
    StateReader reader(bytes);
    std::uint32_t version{}; reader(version);
    if (version != 0x36535756) throw std::invalid_argument("Unsupported world checkpoint schema");
    WorldState state;
    reader(state);
    if (!reader.done()) throw std::invalid_argument("Trailing checkpoint data");
    return state;
}

std::uint64_t checkpoint_digest(std::span<const std::uint8_t> bytes) {
    std::uint64_t hash = 14695981039346656037ull;
    for (const auto byte : bytes) hash = (hash ^ byte) * 1099511628211ull;
    return hash;
}

std::vector<std::uint8_t> encode_checkpoint_delta(std::span<const std::uint8_t> current,
                                                 std::span<const std::uint8_t> baseline) {
    if (current.size() > maximum_world_checkpoint_bytes || baseline.size() > maximum_world_checkpoint_bytes)
        throw std::invalid_argument("Checkpoint delta input too large");
    StateWriter writer;
    writer(static_cast<std::uint32_t>(current.size()));
    writer(checkpoint_digest(baseline));
    writer(checkpoint_digest(current));
    std::size_t cursor{};
    while (cursor < current.size()) {
        const bool changed = difference(current, baseline, cursor) != 0;
        const auto first = cursor++;
        while (cursor < current.size() && cursor - first < 128 && (difference(current, baseline, cursor) != 0) == changed) ++cursor;
        writer.bytes.push_back(static_cast<std::uint8_t>((changed ? 128 : 0) | (cursor - first - 1)));
        if (changed) for (auto index = first; index < cursor; ++index) writer.bytes.push_back(difference(current, baseline, index));
    }
    return std::move(writer.bytes);
}

std::vector<std::uint8_t> decode_checkpoint_delta(std::span<const std::uint8_t> delta,
                                                 std::span<const std::uint8_t> baseline) {
    if (delta.size() > maximum_world_checkpoint_bytes * 2 || delta.size() < 20 || baseline.size() > maximum_world_checkpoint_bytes)
        throw std::invalid_argument("Invalid checkpoint delta size");
    StateReader reader(delta.first(20));
    std::uint32_t size{}; std::uint64_t base_hash{}, hash{};
    reader(size); reader(base_hash); reader(hash);
    if (size > maximum_world_checkpoint_bytes || base_hash != checkpoint_digest(baseline))
        throw std::invalid_argument("Checkpoint delta baseline mismatch");
    std::vector<std::uint8_t> result(size);
    for (std::size_t i = 0; i < std::min(result.size(), baseline.size()); ++i) result[i] = baseline[i];
    std::size_t cursor{}, input = 20;
    while (cursor < result.size()) {
        if (input == delta.size()) throw std::invalid_argument("Truncated checkpoint delta");
        const auto token = delta[input++];
        const auto count = static_cast<std::size_t>((token & 127) + 1);
        if (count > result.size() - cursor || ((token & 128) && count > delta.size() - input))
            throw std::invalid_argument("Invalid checkpoint delta run");
        if (token & 128) for (std::size_t i = 0; i < count; ++i) result[cursor + i] ^= delta[input++];
        cursor += count;
    }
    if (input != delta.size() || checkpoint_digest(result) != hash) throw std::invalid_argument("Checkpoint delta checksum mismatch");
    return result;
}

}