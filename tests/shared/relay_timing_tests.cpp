#include "replication/replication.hpp"
#include "../test.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

using namespace multiplayer;

namespace {

struct Delivery { double arrival; Pose pose; };

void cadence(double rate) {
    SimulationClock clock;
    Replay replay;
    std::vector<Delivery> wire;
    MotionSchedule schedule;
    unsigned sequence{};
    for (unsigned tick = 0; tick < rate * 12; ++tick) {
        const auto now = 5. + tick / rate;
        clock.advance(tick, now);
        if (!schedule.due(clock.seconds(), tick)) continue;
        Pose pose; pose.epoch = 1; pose.sequence = ++sequence; pose.stamp = clock.seconds();
        pose.anchor = {tick * 10.7, 0.}; pose.vertices = {pose.anchor};
        schedule.sent(clock.seconds(), tick);
        wire.push_back({now + .02, std::move(pose)});
    }
    std::size_t delivered{};
    std::optional<Pose> previous;
    double minimum = 1e9, maximum{}, sum{}, squared{};
    unsigned count{};
    for (unsigned frame = 0; frame < 690; ++frame) {
        const auto now = 5. + frame / 60.;
        while (delivered < wire.size() && wire[delivered].arrival <= now) {
            CHECK(replay.receive(wire[delivered].pose, wire[delivered].arrival));
            ++delivered;
        }
        const auto shown = replay.visible(now);
        if (shown && previous && now > 8.) {
            const auto speed = (shown->anchor[0] - previous->anchor[0]) * 60.;
            minimum = std::min(minimum, speed); maximum = std::max(maximum, speed);
            sum += speed; squared += speed * speed; ++count;
        }
        previous = shown;
    }
    CHECK(count > 400);
    const auto mean = sum / count;
    const auto deviation = std::sqrt(std::max(0., squared / count - mean * mean));
    std::printf("sender_hz=%.0f messages_s=%.2f speed_min=%.3f mean=%.3f max=%.3f cv=%.6f reserve_ms=%.3f\n",
        rate, sequence / 12., minimum, mean, maximum, deviation / mean, replay.timing(16.5).playback_delay * 1000);
    CHECK(std::abs(mean - rate * 10.7) < 1.);
    CHECK(deviation / mean < .01);
    CHECK(minimum > rate * 10.7 * .97 && maximum < rate * 10.7 * 1.03);
    CHECK(replay.timing(16.5).playback_delay < 2. / rate + .015);
}

void fixed_cadences() { for (const auto rate : {60., 50., 45., 32., 30.}) cadence(rate); }

void corrected_motion_packets_preserve_every_quantized_component() {
    for (const auto corrected : {1u, 24u, 40u, 56u}) for (const auto amplitude : {3, 31, 127, 1023, 32767}) {
        Motion motion; motion.player = 1; motion.epoch = 7; motion.sequence = 20; motion.stamp = 12.5;
        motion.frame = motion.step = motion.divisions = 1; motion.direction = 1; motion.nodes = 56;
        motion.root = {100.25, -300.5, 2.};
        for (unsigned node = 0; node < corrected; ++node) {
            const auto value = static_cast<int>(node % 3 + 1) * (amplitude / 3);
            motion.corrections.push_back({static_cast<std::uint8_t>(node), {value / 4., -value / 4., .25}});
        }
        const auto legacy = encode_motion(motion), packed = encode_motion(motion, true);
        CHECK(legacy && packed && packed->size() <= legacy->size());
        const auto decoded = decode_motion(*packed);
        CHECK(decoded && decoded->corrections == motion.corrections && decoded->root == motion.root);
        CHECK(decoded->epoch == motion.epoch && decoded->sequence == motion.sequence && decoded->stamp == motion.stamp);
        for (std::size_t length = 0; length < packed->size(); ++length) CHECK(!decode_motion(std::string_view(*packed).substr(0, length)));
        CHECK(!decode_motion(*packed + '\0'));
        if (amplitude == 3 && corrected == 40) {
            CHECK(packed->starts_with("VMS2"));
            std::printf("corrected_nodes=%u legacy_payload=%zu packed_payload=%zu geometry=identical\n", corrected, legacy->size(), packed->size());
        }
    }
    Motion motion; motion.player = 1; motion.frame = motion.step = motion.divisions = 1; motion.direction = 1;
    motion.nodes = 1; motion.corrections.push_back({0, {0., 0., 0.}});
    auto packet = encode_motion(motion, true); CHECK(packet && packet->starts_with("VMS2"));
    packet->back() |= static_cast<char>(0x80); CHECK(!decode_motion(*packet));
    motion.corrections[0].second[0] = .1; CHECK(!encode_motion(motion, true));
    motion.corrections[0].second[0] = 9000.; CHECK(!encode_motion(motion, true));
}

void irregular_samples_hitches_loss_stops_and_reversals_keep_bounded_motion() {
    for (const bool hitch : {false, true}) {
        SimulationClock clock; MotionSchedule schedule; Replay replay;
        std::vector<Delivery> wire, truth;
        double now = 5., position{}, previous_stamp = -1., maximum_lag{};
        unsigned sequence{};
        constexpr std::array intervals{.017, .024, .031, .019, .027};
        constexpr std::array jitter{.001, .004, .000, .003, .002};
        for (unsigned tick = 0; tick < 600; ++tick) {
            now += intervals[tick % intervals.size()];
            if (hitch && (tick == 190 || tick == 390)) now += .18;
            if (tick < 220 || tick >= 250) position += tick < 350 ? 10.7 : -10.7;
            const auto capture = now + jitter[tick % jitter.size()];
            clock.advance(tick, capture);
            CHECK(clock.seconds() > previous_stamp && clock.seconds() <= capture);
            previous_stamp = clock.seconds(); maximum_lag = std::max(maximum_lag, clock.lag());
            Pose pose; pose.epoch = 1; pose.stamp = capture; pose.anchor = {position, 0.}; pose.vertices = {pose.anchor};
            truth.push_back({capture, pose});
            if (!schedule.due(clock.seconds(), tick)) continue;
            schedule.sent(clock.seconds(), tick);
            pose.stamp = clock.seconds(); pose.sequence = ++sequence;
            if (sequence % 7 != 0) wire.push_back({capture + .02 + (sequence % 5 == 0 ? .035 : 0.), pose});
        }
        std::ranges::sort(wire, {}, &Delivery::arrival);
        std::size_t next{}, shown_count{};
        double previous_x{}, maximum_step{}, maximum_error{};
        std::vector<double> errors;
        bool have_previous{}, reversed{};
        const auto offset = wire.front().arrival - wire.front().pose.stamp;
        for (unsigned frame = 0; 5. + frame / 60. < now; ++frame) {
            const auto draw = 5. + frame / 60.;
            while (next < wire.size() && wire[next].arrival <= draw) {
                static_cast<void>(replay.receive(wire[next].pose, wire[next].arrival)); ++next;
            }
            const auto pose = replay.visible(draw);
            if (!pose) continue;
            ++shown_count;
            if (have_previous) {
                maximum_step = std::max(maximum_step, std::abs(pose->anchor[0] - previous_x));
                reversed = reversed || pose->anchor[0] < previous_x - .1;
            }
            previous_x = pose->anchor[0]; have_previous = true;
            const auto sample_time = pose->stamp - offset;
            const auto right = std::ranges::upper_bound(truth, sample_time, {}, &Delivery::arrival);
            if (right == truth.begin() || right == truth.end() || draw < 6.) continue;
            const auto& left = *std::prev(right);
            const auto fraction = (sample_time - left.arrival) / (right->arrival - left.arrival);
            const auto expected = std::lerp(left.pose.anchor[0], right->pose.anchor[0], fraction);
            const auto error = std::abs(expected - pose->anchor[0]);
            errors.push_back(error); maximum_error = std::max(maximum_error, error);
        }
        std::ranges::sort(errors);
        CHECK(errors.size() > 400 && shown_count > 500 && reversed);
        const auto p95 = errors[errors.size() * 95 / 100];
        std::printf("irregular hitch=%d sent=%u lag_max_ms=%.3f phase_error_p95=%.3f max=%.3f draw_step_max=%.3f\n",
            hitch, sequence, maximum_lag * 1000, p95, maximum_error, maximum_step);
        CHECK(maximum_lag < .2 && p95 < 25. && maximum_error < 80. && maximum_step < 80.);
    }
}

void native_pause_resume_and_tick_reset_keep_stamps_monotonic() {
    SimulationClock clock; MotionSchedule schedule; Replay replay;
    double previous = -1.; unsigned sequence{}, native_tick{};
    for (unsigned frame = 0; frame < 360; ++frame) {
        const auto now = 5. + frame / 32.;
        const bool paused = frame >= 80 && frame < 160;
        if (!paused) ++native_tick;
        if (frame == 240) { native_tick = 0; schedule.reset(); }
        clock.advance(native_tick, now);
        CHECK(clock.seconds() > previous); previous = clock.seconds();
        if (paused) continue;
        if (frame == 160) schedule.reset();
        if (!schedule.due(clock.seconds(), native_tick)) continue;
        schedule.sent(clock.seconds(), native_tick);
        Pose pose; pose.epoch = frame < 240 ? 1 : 2; pose.sequence = ++sequence; pose.stamp = clock.seconds();
        pose.anchor = {native_tick * 10., 0.}; pose.vertices = {pose.anchor};
        CHECK(replay.receive(pose, now + .02));
        CHECK(replay.visible(now + .02));
    }
    Pose stale; stale.epoch = 1; stale.sequence = ++sequence; stale.stamp = previous + .01;
    CHECK(!replay.receive(stale, previous + .04));
}

}

int main() { return run_tests({fixed_cadences, corrected_motion_packets_preserve_every_quantized_component,
    irregular_samples_hitches_loss_stops_and_reversals_keep_bounded_motion, native_pause_resume_and_tick_reset_keep_stamps_monotonic}); }