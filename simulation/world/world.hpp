#pragma once

#include "movement/actor_movement.hpp"
#include "assets/script_value.hpp"
#include "world_transformations.hpp"
#include "world_control.hpp"

#include <deque>
#include <set>

namespace multiplayer::simulation {

using ActionId = std::uint32_t;

struct ScriptActionDefinition {
    AuthoredElement authored;
    std::vector<ActionId> children;
};

struct ScriptLoopDefinition {
    std::vector<AuthoredElement> events, conditions;
    std::vector<ActionId> actions;
};

struct TriggerProgram {
    std::map<std::string, ScriptVariable> variables;
    std::vector<ScriptLoopDefinition> loops;
    std::vector<ScriptActionDefinition> actions;
};

struct ScriptProgress {
    ActionId action{};
    std::vector<ScriptProgress> children;
    std::uint64_t cursor{};
    unsigned elapsed{}, duration{};
    bool initialized{}, complete{};
    bool operator==(const ScriptProgress&) const = default;
};

struct ScriptJob {
    EntityId trigger{};
    std::vector<ScriptProgress> actions;
    std::uint64_t cursor{};
    bool operator==(const ScriptJob&) const = default;
};

struct TriggerState {
    std::map<std::string, ScriptVariable> variables;
    std::map<std::uint64_t, ScriptScalar> watched_values;
    std::map<std::uint64_t, bool> line_sides;
    std::optional<int> timer;
    bool visible{};
    bool operator==(const TriggerState&) const = default;
};

struct WorldActor {
    ActorMovementState movement;
    std::set<EntityId> active_triggers, collected_items, collected_tricks;
    std::map<ActorId, unsigned> taser_timers;
    std::uint64_t release_tick{};
    unsigned coins{}, bonuses{}, tricks{};
    bool visible{};
    bool operator==(const WorldActor&) const = default;
};

struct WorldPrimitive {
    EntityId runner{};
    SkeletonState skeleton;
    MovePlaybackState playback;
    std::optional<std::string> requested_move;
    int requested_frame{-1};
    unsigned lifetime{};
    bool struck{}, visible{true};
    bool operator==(const WorldPrimitive&) const = default;
};

struct WorldCamera {
    Vector3 current, previous, target_current, target_previous;
    std::optional<ActorId> follow;
    float zoom{.5f}, fluency{2.f}, max_speed{50.f};
    bool operator==(const WorldCamera&) const = default;
};

enum class WorldOutcome { running, won, lost, dead, captured };
enum class WorldNoticeKind { movement, sound, effect, camera, outcome, message, diagnostic, primitive_animation, item, runner_execution };

struct WorldNotice {
    std::uint64_t tick{};
    WorldNoticeKind kind{};
    std::optional<ActorId> actor;
    std::optional<EntityId> runner;
    std::string text;
    int value{};
    std::map<std::string, std::string> parameters;
    bool operator==(const WorldNotice&) const = default;
};

struct WorldPresentationNotice {
    std::uint64_t sequence{}, tick{};
    WorldNotice notice;
    bool operator==(const WorldPresentationNotice&) const = default;
};

struct WorldState {
    std::uint64_t tick{};
    std::uint64_t presentation_sequence{};
    std::deque<WorldPresentationNotice> presentation;
    WorldControlState control;
    SimulationRandom random;
    std::vector<RunnerState> runners;
    std::vector<WorldActor> actors;
    std::vector<WorldPrimitive> primitives;
    std::map<EntityId, TriggerState> triggers;
    std::map<EntityId, std::vector<ActorId>> arrest_targets;
    std::deque<ScriptJob> pending_jobs;
    std::vector<ScriptJob> delayed_jobs;
    std::vector<TransformationState> transformations;
    WorldCamera camera;
    WorldOutcome outcome{WorldOutcome::running};
    std::optional<ActorId> outcome_actor;
    unsigned outcome_delay{};
    bool missed_wall_jump{}, wall_input{};
    bool operator==(const WorldState&) const = default;
};

void advance_primitive_debris(const LevelAssets&, std::span<const RunnerState>, WorldPrimitive&);

struct WorldOptions {
    std::uint64_t seed{1};
    bool simulate_npcs{true};
    std::string controlled_model;
    bool suppress_pursuer{};
    bool allows_pause{};
    float coin_spawn_chance{1.f};
    bool shared_stage{};
};

struct ExitDoor {
    Bounds panel;
    std::optional<EntityId> trigger;
};

class SimulationWorld {
public:
    SimulationWorld(const SimulationAssets& assets, const LevelAssets& level, WorldOptions options = {});
    void press(ActorId actor, ActionKey key);
    void control(WorldControl command);
    void tick();
    const WorldState& state() const { return state_; }
    const std::vector<WorldNotice>& notices() const { return notices_; }
    ActorId controlled_actor() const { return controlled_; }
    void restore(const WorldState& state);
    std::span<const ExitDoor> exits() const { return exits_; }

private:
    void select_coin_spawns();
    const SimulationAssets& assets_;
    const LevelAssets& level_;
    WorldOptions options_;
    WorldState state_;
    std::vector<WorldNotice> notices_;
    std::vector<MovementNotice> movement_notices_;
    std::map<EntityId, TriggerProgram> programs_;
    std::vector<TransformationDefinition> transformations_;
    ActorId controlled_{};
    unsigned action_budget_{};
    bool processing_jobs_{};

    WorldActor* model(std::string_view name);
    WorldActor& actor(ActorId id);
    const AuthoredElement& profile(ActorId id) const;
    void withdraw(ActorId actor);
    void spawn(ActorId actor, EntityId spawn, bool initial = false);
    std::vector<ExitDoor> exits_;
    void prepare_exits();
    void collide_exit(WorldActor& target);
    void compile_triggers();
    unsigned start_transformation(std::uint32_t object, std::string_view name);
    void advance_transformations();
    bool advance_control();
    void start_crouch();
    void emit(WorldNoticeKind kind, std::string text = {}, std::optional<ActorId> actor = {},
              std::optional<EntityId> runner = {}, int value = 0);
    ScriptScalar resolve(EntityId trigger, std::string_view value, unsigned depth = 0);
    ScriptScalar value(EntityId trigger, std::string_view text);
    bool condition(EntityId trigger, const AuthoredElement& condition);
    void fire(EntityId trigger, std::string_view event, std::optional<ActorId> actor = {},
              std::string_view key = {}, std::optional<std::uint64_t> event_index = {});
    void process_jobs();
    bool run_job(ScriptJob& job);
    bool run_action(EntityId trigger, ScriptProgress& progress);
    void tick_delayed_jobs();
    void collide_trigger(EntityId trigger, WorldActor& actor);
    void trigger_edges(WorldActor& actor);
    void trigger_visibility();
    void advance_camera();
    void collect_items(WorldActor& actor);
    MovementEnvironment movement_environment(WorldActor& actor);
    void activate_area(EntityId area, WorldActor& actor);
    void deactivate_area(EntityId area);
    void arrest(EntityId area, WorldActor& actor);
    void create_primitives();
    void advance_primitives();
    void collide_primitives(WorldActor& actor);
    void update_catching(WorldActor& actor);
    void apply_outcome(WorldOutcome outcome, ActorId actor, unsigned delay);
    bool in_object(EntityId runner, std::uint32_t object, bool recursive) const;
};

}