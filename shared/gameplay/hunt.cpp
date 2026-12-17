#include "hunter.hpp"
#include "replication/runner_crouch.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace multiplayer {
namespace {

constexpr double charge = .5;
constexpr double cooldown = 3.;
constexpr double ability_timeout = 8.;
constexpr double speed = 1800.;
constexpr double range = 2400.;
constexpr double radius = 16.;

}

bool hunter_can_shoot(std::string_view name, bool run_window) noexcept {
    constexpr std::string_view moves[]{
        "RunForward", "Jump", "JumpFromStand", "JumpOneLeg", "JumpOneLegFly", "JumpOneLegHigh",
        "JumpOneLegHighFly", "JumpInSitFly", "JumpOff", "Fly", "FlyFromSlope", "SlopeRun",
        "SlopeJump", "SlopeJumpInSit", "SlopeJumpInSitFly", "SlopeJumpOff"
    };

    return !name.starts_with("RunFast") && !name.starts_with("FastRun")
        && (run_window || std::ranges::find(moves, name) != std::end(moves));
}

namespace {

bool can_shoot(const CombatFrame& combat) noexcept { return hunter_can_shoot(combat.animation, combat.run_window); }

bool vulnerable(const ContactFrame& frame, const CombatFrame& combat, std::span<const std::string> immunity) {
    constexpr unsigned blocked = 2;
    constexpr unsigned cutscene = 8;

    const std::string_view name = combat.animation;
    const bool cuts = name.size() >= 2 && (name[0] == 'C' || name[0] == 'c') && (name[1] == 'S' || name[1] == 's');
    return frame.flags < 16 && (frame.flags & (1 | blocked | cutscene)) == 1
        && !name.empty() && !cuts && !std::ranges::binary_search(immunity, name, std::less<>{});
}

Point difference(Point a, Point b) noexcept { return {a[0] - b[0], a[1] - b[1]}; }

std::optional<double> segment_box(Point a, Point b, const std::array<double, 4>& box, double padding = 0) {
    double enter = 0, leave = 1;
    for (unsigned axis = 0; axis < 2; ++axis) {
        const auto left = box[axis] - padding;
        const auto right = box[axis + 2] + padding;
        const auto delta = b[axis] - a[axis];
        if (std::abs(delta) < 1e-12) {
            if (a[axis] < left || a[axis] > right) return {};
        } else {
            const auto start = (left - a[axis]) / delta;
            const auto end = (right - a[axis]) / delta;
            enter = std::max(enter, std::min(start, end));
            leave = std::min(leave, std::max(start, end));
            if (enter > leave) return {};
        }
    }
    return enter;
}

std::optional<double> segment_circle(Point a, Point b, Point center, double extent) {
    const auto [vx, vy] = difference(b, a);
    const auto [x, y] = difference(a, center);
    const auto aa = vx*vx + vy*vy;
    const auto bb = 2 * (x*vx + y*vy);
    const auto cc = x*x + y*y - extent*extent;
    if (cc <= 0) return 0.;
    const auto discriminant = bb*bb - 4*aa*cc;
    if (aa == 0 || discriminant < 0) return {};
    const auto hit = (-bb - std::sqrt(discriminant)) / (2*aa);
    if (hit >= 0 && hit <= 1) return hit;
    return {};
}

double cross(Point a, Point b) noexcept { return a[0] * b[1] - a[1] * b[0]; }

std::optional<double> segment_polygon(Point a, Point b, std::span<const Point> vertices) {
    bool inside = true;
    std::optional<double> hit;
    for (std::size_t i = 0; i < vertices.size(); ++i) {
        const auto first = vertices[i];
        const auto last = vertices[(i + 1) % vertices.size()];
        const auto edge = difference(last, first);
        const auto length = std::hypot(edge[0], edge[1]);
        const auto relative = [&](Point point) -> Point {
            const auto offset = difference(point, first);
            return {(offset[0] * edge[0] + offset[1] * edge[1]) / length, cross(edge, offset) / length};
        };
        inside = inside && cross(edge, difference(a, first)) >= 0;
        auto entry = segment_box(relative(a), relative(b), {0., -radius, length, radius});
        for (const auto vertex : {first, last}) {
            const auto circle = segment_circle(a, b, vertex, radius);
            if (circle && (!entry || *circle < *entry)) entry = circle;
        }
        if (entry && (!hit || *entry < *hit)) hit = entry;
    }
    return inside ? std::optional{0.} : hit;
}

std::optional<double> segment_capsule(Point a, Point b, const std::array<double, 4>& bounds) {
    const auto [left, top, right, bottom] = bounds;
    const auto center = (left + right) / 2;
    const auto body = std::min({(right - left) / 2, (bottom - top) / 2, 40.});
    const auto extent = body + radius;
    const auto first = top + body;
    const auto last = bottom - body;
    auto hit = segment_box(a, b, {center - extent, first, center + extent, last});
    for (const auto y : {first, last}) {
        const auto entry = segment_circle(a, b, {center, y}, extent);
        if (entry && (!hit || *entry < *hit)) hit = entry;
    }
    return hit;
}

Point lerp_frame(const ContactFrame& before, const ContactFrame& after, double stamp) noexcept {
    const auto fraction = (stamp - before.stamp) / (after.stamp - before.stamp);
    return {std::lerp(before.position[0], after.position[0], fraction),
            std::lerp(before.position[1], after.position[1], fraction)};
}

std::array<double, 4> read_box(const Json& value) {
    if (!value.is_array() || value.size() != 4) throw std::invalid_argument("Invalid Hunter wall");
    std::array<double, 4> box{};
    for (std::size_t i = 0; i < box.size(); ++i) {
        const auto edge = number(value[i]);
        if (!edge || std::abs(*edge) > 1e7) throw std::invalid_argument("Invalid Hunter wall coordinate");
        box[i] = *edge;
    }
    if (box[2] < box[0] || box[3] < box[1]) throw std::invalid_argument("Inverted Hunter wall");
    return box;
}

std::vector<Point> read_polygon(const Json& value) {
    if (!value.is_object() || value.size() != 1 || !value.contains("vertices")) {
        throw std::invalid_argument("Invalid Hunter polygon");
    }
    const auto& points = value.at("vertices");
    if (!points.is_array() || points.size() < 3 || points.size() > 8) {
        throw std::invalid_argument("Invalid Hunter polygon vertices");
    }
    std::vector<Point> vertices;
    for (const auto& point : points) {
        if (!point.is_array() || point.size() != 2) throw std::invalid_argument("Invalid Hunter polygon vertex");
        const auto x = number(point[0]), y = number(point[1]);
        if (!x || !y || std::abs(*x) > 1e7 || std::abs(*y) > 1e7) {
            throw std::invalid_argument("Invalid Hunter polygon coordinate");
        }
        vertices.push_back({*x, *y});
    }
    for (std::size_t i = 0; i < vertices.size(); ++i) {
        const auto edge = difference(vertices[(i + 1) % vertices.size()], vertices[i]);
        if (std::hypot(edge[0], edge[1]) < 1e-6) throw std::invalid_argument("Degenerate Hunter polygon edge");
        for (std::size_t j = 0; j < vertices.size(); ++j) {
            if (j != i && j != (i + 1) % vertices.size()
                && cross(edge, difference(vertices[j], vertices[i])) <= 0.) {
                throw std::invalid_argument("Hunter polygon must be strictly convex and counterclockwise");
            }
        }
    }
    return vertices;
}

}

void Hunt::reset() {
    rules_ = {};
    contacts_ = {};
    combat_.clear();
    hits_.clear();
    impacts_.clear();
    projectiles_.clear();
    ability_ = {};
    serial_ = 0;
    granted_at_ = cooldown_ = 0;
    fired_ = updated_ = false;
    charge_target_ = 0;
    charge_serial_ = 0;
    charge_started_ = 0;
    charge_shooting_ = false;
}

bool Hunt::receive(Round& round, PlayerId player, std::uint32_t epoch, std::string_view session,
                   const HunterSample& sample, double now) {
    const auto& state = round.state();
    const auto member = state.players.find(player);
    const auto stamp = sample.pose.stamp;
    if (!uses_contact(state.mode) || state.phase != Phase::running || sample.session != session
        || sample.round != state.round || sample.epoch != epoch || member == state.players.end()
        || member->second.life != Life::running || !std::isfinite(stamp) || stamp < member->second.release_at
        || stamp < now - .2 || stamp > now + .025) {
        return false;
    }
    if (state.mode == Mode::infection && (sample.combat || std::ranges::any_of(sample.contacts, [stamp](const ContactFrame& frame) {
            return frame.stamp > stamp + .025;
        }))) return false;
    if (sample.rules && valid_rules(*sample.rules)) {
        for (const auto& contact : sample.contacts) {
            if (contact.stamp >= member->second.release_at && contacts_.add(player, epoch, contact, now)) {
                round.contact(player, contact.stamp, now);
            }
        }
    }
    if (state.mode == Mode::hunter && sample.combat && sample.pose.flags < 16) {
        auto& history = combat_[player];
        if (!history.data.empty() && (epoch < history.epoch || (epoch == history.epoch
            && (sample.pose.tick <= history.data.back().frame.tick
                || sample.pose.stamp <= history.data.back().frame.stamp)))) {
            return true;
        }
        if (history.epoch != epoch) history = {};
        history.epoch = epoch;
        const auto& combat = *sample.combat;
        const bool crouching = player != state.hunter && combat.crouching
            && (combat.authoritative_crouch || runner_can_crouch(combat.animation, combat.run_window))
            && vulnerable(sample.pose, combat, immunity_);
        const bool changed_move = history.crouch_held && !history.data.empty()
            && ((!combat.authoritative_crouch && combat.animation != history.data.back().combat.animation)
                || combat.direction != history.data.back().combat.direction);
        if ((!crouching || changed_move) && stamp < history.crouch_until) {
            history.crouch_until = stamp;
            history.crouch_ready = stamp + crouch_recovery;
        }
        if (crouching && !history.crouch_held && stamp >= history.crouch_ready) {
            history.crouch_until = stamp + crouch_duration;
            history.crouch_ready = history.crouch_until + crouch_recovery;
        }
        history.crouch_held = crouching;
        const auto protected_until = crouching && stamp < history.crouch_until ? history.crouch_until : 0.;
        history.data.push_back({sample.pose, combat, protected_until});
        if (history.data.size() > 96) history.data.pop_front();
    }
    return true;
}

bool Hunt::action(const RoundState& state, PlayerId player, const Json& message, double now) {
    if (state.mode != Mode::hunter || state.phase != Phase::running || player != state.hunter) return false;
    const auto& member = state.players.at(player);
    const auto kind = message.value("kind", Json{});
    const auto timestamp = number(message.value("occurred_at", Json{}));
    const auto request = kind == "shoot";
    if (member.life != Life::running || !timestamp || *timestamp < member.release_at || *timestamp < now - .5
        || *timestamp > now + (request ? .025 : 0.)) {
        return false;
    }
    const auto found = combat_.find(player);
    if (found == combat_.end() || found->second.data.empty()) return false;
    const auto& history = found->second.data;
    const auto& recent = history.back();
    if (request) {
        if (!ability_.empty() || now - recent.frame.stamp > .2 || serial_ == UINT32_MAX) return false;
        if (now < cooldown_ || !can_shoot(recent.combat)) return false;
        ability_ = "shoot";
        ++serial_;
        granted_at_ = now;
        fired_ = false;
        update_charge(state, now);
        updated_ = true;
        return true;
    }
    if (ability_.empty() || integer(message.value("elapsed", Json{}), UINT32_MAX) != serial_) return false;
    if (kind == "ability_cancel" && !fired_) {
        ability_ = {};
    } else if (kind == "ability_done" && fired_) {
        ability_ = {};
    } else if (kind == "shot_fire" && ability_ == "shoot" && !fired_ && now >= granted_at_ + charge) {
        if (!fire(state.level, history, std::max(*timestamp, granted_at_ + charge), now)) return false;
    } else {
        return false;
    }
    update_charge(state, now);
    updated_ = true;
    return true;
}

bool Hunt::fire(std::string_view level, const std::deque<Sample>& history, double stamp, double now) {
    for (const auto& sample : history) {
        if (granted_at_ <= sample.frame.stamp && sample.frame.stamp <= stamp && !can_shoot(sample.combat)) {
            return false;
        }
    }
    const auto aim = std::ranges::min_element(history, {}, [stamp](const Sample& sample) {
        return std::abs(sample.frame.stamp - stamp);
    });
    if (now - aim->frame.stamp > .5 || !can_shoot(aim->combat)) return false;
    const auto origin = aim->combat.aim_origin.value_or(aim->combat.origin);
    const Point end{origin[0] + aim->combat.direction * range, origin[1]};
    const auto walls = geometry_.find(level);
    double fraction = walls == geometry_.end() ? 0. : 1.;
    if (walls != geometry_.end()) {
        for (const auto& wall : walls->second) {
            auto hit = segment_box(origin, end, wall.bounds, radius);
            if (hit && !wall.vertices.empty()) hit = segment_polygon(origin, end, wall.vertices);
            if (hit) fraction = std::min(fraction, *hit);
        }
    }
    projectiles_.push_back({serial_, stamp, origin, aim->combat.direction, stamp + fraction * range / speed, stamp});
    fired_ = true;
    cooldown_ = stamp + cooldown;
    return true;
}

void Hunt::trace_projectiles(const RoundState& round, double now) {
    for (auto& shot : projectiles_) {
        if (shot.hit) continue;
        const auto end = std::min(now, shot.end);
        const auto position = [&](double stamp) -> Point {
            return {shot.origin[0] + shot.direction * speed * std::max(0., stamp - shot.stamp), shot.origin[1]};
        };
        std::optional<std::pair<double, PlayerId>> first_hit;
        for (const auto& [id, member] : round.players) {
            const auto track = combat_.find(id);
            if (id == round.hunter || member.life != Life::running || track == combat_.end()) continue;
            const auto& samples = track->second.data;
            if (samples.size() < 2 || now - samples.back().frame.stamp > .2) continue;
            auto bounds = samples.back().combat.bounds;
            for (unsigned axis = 0; axis < bounds.size(); ++axis) {
                bounds[axis] -= samples.back().frame.position[axis % 2];
            }
            for (auto right = std::next(samples.begin()); right != samples.end(); ++right) {
                const auto& a = *std::prev(right);
                const auto& b = *right;
                const auto left_time = std::max({a.frame.stamp, shot.cursor, a.protected_until});
                const auto right_time = std::min(b.frame.stamp, end);
                if (right_time <= left_time || b.frame.stamp - a.frame.stamp > .1000001
                    || !vulnerable(a.frame, a.combat, immunity_) || !vulnerable(b.frame, b.combat, immunity_)) {
                    continue;
                }
                const auto left = difference(position(left_time), lerp_frame(a.frame, b.frame, left_time));
                const auto right_position = difference(position(right_time), lerp_frame(a.frame, b.frame, right_time));
                if (const auto hit = segment_capsule(left, right_position, bounds)) {
                    const std::pair candidate{std::lerp(left_time, right_time, *hit), id};
                    if (candidate.first >= b.frame.stamp && b.protected_until > b.frame.stamp) continue;
                    if (!first_hit || candidate < *first_hit) first_hit = candidate;
                }
            }
        }
        if (first_hit) {
            shot.hit = true;
            shot.end = first_hit->first;
            hits_[first_hit->second] = {shot.id, shot.end};
            impacts_.push_back({first_hit->second, shot.id, shot.end});
            updated_ = true;
        }
        shot.cursor = std::max(shot.cursor, end - .2);
    }
    if (std::erase_if(projectiles_, [now](const Projectile& shot) { return now - shot.end >= .5; })) {
        updated_ = true;
    }
}

void Hunt::advance_ability(const RoundState& state, double now) {
    const auto found = combat_.find(state.hunter);
    if (ability_.empty() || found == combat_.end() || found->second.data.empty()) return;
    const auto& history = found->second.data;
    if (ability_ == "shoot") {
        if (fired_ && now > granted_at_ + charge + 1. / 60) { ability_ = {}; updated_ = true; }
        else if (!fired_ && now >= granted_at_ + charge) {
            if (!fire(state.level, history, granted_at_ + charge, now)) ability_ = {};
            updated_ = true;
        }
    }
}

void Hunt::tick(Round& round, double now, bool authoritative) {
    impacts_.clear();
    const auto& state = round.state();
    if (state.mode == Mode::infection) {
        if (state.phase != Phase::running) return;
        std::map<PlayerId, double> positions;
        for (const auto& [id, member] : state.players) {
            if (member.life != Life::running) continue;
            if (const auto x = contacts_.horizontal_position(id, now)) positions.emplace(id, *x);
        }
        round.update_pursuit(positions);
        if (state.recovery_speed) {
            contacts_.reset_progress();
            double gap = round.recovery_gap();
            for (const auto& [source, infected] : state.players) {
                if (!infected.infectious_at || infected.life != Life::running) continue;
                for (const auto& [target, runner] : state.players) {
                    if (!runner.infectious_at && runner.life == Life::running)
                        gap = std::min(gap, contacts_.horizontal_gap(source, target, now));
                }
            }
            round.update_recovery(now, gap);
            return;
        }
        constexpr double contact_freshness = .25;
        constexpr double minimum_contact_duration = .30;
        for (const auto& [source, infected] : state.players) {
            if (infected.life != Life::running || !infected.infectious_at || now < *infected.infectious_at
                || now - infected.last_contact > contact_freshness) continue;
            const ContactTiming timing{std::max(state.contact_resume, *infected.infectious_at), minimum_contact_duration,
                                       now - contact_freshness, round.rules().rear_reach_players * round.rules().player_width};
            for (const auto& [target, runner] : state.players) {
                if (runner.life == Life::running && !runner.infectious_at && now - runner.last_contact <= contact_freshness
                    && contacts_.caught(source, target, rules_, timing)) {
                    round.infect(source, target, now);
                    if (state.phase != Phase::running) return;
                }
            }
        }
        return;
    }
    update_charge(state, now);
    if (state.mode != Mode::hunter || state.phase != Phase::running
        || state.players.at(state.hunter).life != Life::running) return;
    if (!ability_.empty() && now - granted_at_ > ability_timeout) {
        ability_ = {};
        updated_ = true;
    }
    if (ability_ == "shoot" && !fired_) {
        const auto& history = combat_.at(state.hunter).data;
        const auto interrupted = [this](const Sample& sample) {
            return sample.frame.stamp >= granted_at_ && !can_shoot(sample.combat);
        };
        if (!history.empty() && (!can_shoot(history.back().combat) || std::ranges::any_of(history, interrupted))) {
            ability_ = {};
            updated_ = true;
        }
    }
    if (authoritative) advance_ability(state, now);
    trace_projectiles(state, now);
    for (const auto& [id, member] : state.players) {
        if (id != state.hunter && member.life == Life::running && contacts_.caught(state.hunter, id, rules_)) {
            round.caught(id, now);
        }
    }
    update_charge(state, now);
}

void Hunt::update_charge(const RoundState& state, double now) {
    const auto hunter = state.players.find(state.hunter);
    const auto eligible_target = [&](PlayerId id) {
        const auto member = state.players.find(id);
        return state.mode == Mode::hunter && state.phase == Phase::running
            && hunter != state.players.end() && hunter->second.life == Life::running
            && member != state.players.end() && id != state.hunter && member->second.life == Life::running
            && contacts_.in_catch_range(state.hunter, id, rules_, now);
    };
    auto target = eligible_target(charge_target_) ? charge_target_ : PlayerId{};
    if (!target) {
        for (const auto& [id, member] : state.players) {
            if (eligible_target(id)) { target = id; break; }
        }
    }
    auto shooting = state.mode == Mode::hunter && state.phase == Phase::running
        && hunter != state.players.end() && hunter->second.life == Life::running
        && ability_ == "shoot" && !fired_;
    if (target == charge_target_ && shooting == charge_shooting_) return;
    const bool starting = (shooting && !charge_shooting_)
        || ((target || shooting) && !charge_target_ && !charge_shooting_);
    if (starting) {
        if (charge_serial_ == UINT32_MAX) { target = 0; shooting = false; }
        else { ++charge_serial_; charge_started_ = now; }
    }
    charge_target_ = target;
    charge_shooting_ = shooting;
    updated_ = true;
}

Json Hunt::snapshot() const {
    auto hits = Json::object();
    auto hit_times = Json::object();
    for (const auto& [id, hit] : hits_) {
        hits[std::to_string(id)] = hit.shot;
        hit_times[std::to_string(id)] = hit.stamp;
    }
    auto shots = Json::array();
    for (const auto& shot : projectiles_) {
        shots.push_back({{"id", shot.id}, {"stamp", shot.stamp}, {"origin", shot.origin}, {"direction", shot.direction},
                         {"end", shot.end}});
    }
    return {{"runner_crouch", true}, {"runner_crouch_grounded", true}, {"runner_crouch_full", true},
            {"hand_charge", {{"target", charge_target_}, {"serial", charge_serial_},
                             {"started_at", charge_started_}, {"shooting", charge_shooting_}}},
            {"catch_radius", rules_.distance}, {"contact_seconds", rules_.time},
            {"catch_height_factor", rules_.height_factor}, {"catch_frames", rules_.frames()},
            {"abilities", {{"serial", serial_}, {"kind", ability_}, {"fired", fired_},
                           {"hits", std::move(hits)}, {"hit_times", std::move(hit_times)},
                           {"shot_ready_at", cooldown_}, {"shot_cooldown", cooldown}, {"shots", std::move(shots)}}}};
}

void Hunt::set_geometry(Json walls, Json immunity) {
    if (!walls.is_object() || walls.size() > 80 || !immunity.is_array() || immunity.size() > 512) {
        throw std::invalid_argument("Invalid Hunter geometry resources");
    }
    decltype(geometry_) geometry;
    std::vector<std::string> names;
    for (const auto& [level, boxes] : walls.items()) {
        if (level.empty() || level.size() > 160 || !boxes.is_array() || boxes.size() > 8192) {
            throw std::invalid_argument("Invalid Hunter wall list");
        }
        auto& result = geometry[level];
        result.reserve(boxes.size());
        for (const auto& box : boxes) {
            if (box.is_array()) {
                result.push_back({read_box(box), {}});
                continue;
            }
            auto vertices = read_polygon(box);
            Box bounds{vertices[0][0], vertices[0][1], vertices[0][0], vertices[0][1]};
            for (const auto& point : vertices) {
                for (std::size_t axis = 0; axis < 2; ++axis) {
                    bounds[axis] = std::min(bounds[axis], point[axis]);
                    bounds[axis + 2] = std::max(bounds[axis + 2], point[axis]);
                }
            }
            result.push_back({bounds, std::move(vertices)});
        }
    }
    for (const auto& animation : immunity) {
        if (!animation.is_string() || animation.get_ref<const std::string&>().empty()
            || animation.get_ref<const std::string&>().size() > 128) {
            throw std::invalid_argument("Invalid Hunter immunity list");
        }
        names.push_back(animation.get<std::string>());
    }
    std::ranges::sort(names);
    geometry_ = std::move(geometry);
    immunity_ = std::move(names);
}

}