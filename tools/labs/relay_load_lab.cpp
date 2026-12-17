#include "protocol/activity_wire.hpp"
#include "room.hpp"

#include <chrono>
#include <fstream>
#include <iostream>

using namespace multiplayer;

namespace {

class CounterTransport final : public Transport {
public:
    std::uint64_t bytes{}, packets{}, reliable_bytes{}, reliable_packets{};
    bool send(Connection, std::string_view packet, bool reliable) override {
        if (reliable) { reliable_bytes += packet.size(); ++reliable_packets; }
        else { bytes += packet.size(); ++packets; }
        return true;
    }
    void close(Connection, const char* reason) override { throw std::runtime_error(reason); }
};

Json measure(const PlayerState& state, Motion motion, bool packed, unsigned players, std::optional<Pose> captured_full = {}) {
    CounterTransport transport; Room room(transport, players);
    for (unsigned player = 1; player <= players; ++player) {
        if (!room.join(player, static_cast<PlayerId>(player), state.appearance)
            || !room.receive(player, control({{"type", "state"}, {"state", write_state(state)}}), 100.))
            throw std::runtime_error("Unable to prepare benchmark room");
    }
    transport.bytes = transport.packets = transport.reliable_bytes = transport.reliable_packets = 0;
    constexpr unsigned updates = 1200;
    using Clock = std::chrono::steady_clock;
    double encode_us{}, route_us{};
    std::uint64_t uplink_bytes{}, uplink_packets{}, full_bytes{}, full_packets{};
    for (unsigned update = 0; update < updates; ++update) {
        for (unsigned player = 1; player <= players; ++player) {
            motion.player = static_cast<PlayerId>(player); motion.sequence = update + 1; motion.stamp = 100. + update / 30.;
            const auto start = Clock::now();
            const bool full = captured_full.has_value() || update % 60 == 59;
            std::optional<std::string> packet;
            if (full) {
                Pose pose = captured_full.value_or(Pose{});
                pose.player = motion.player; pose.epoch = state.epoch; pose.sequence = motion.sequence; pose.stamp = motion.stamp;
                pose.level = state.level_hash; pose.mesh = state.mesh_hash;
                if (!captured_full) {
                    pose.anchor = {motion.root[0], motion.root[1]};
                    pose.vertices.resize(state.mesh->at("count").get<unsigned>(), pose.anchor);
                    if (state.mesh->contains("node_names")) pose.depths.resize(pose.vertices.size());
                }
                packet = encode_pose(pose);
            } else packet = encode_motion(motion, packed);
            encode_us += std::chrono::duration<double, std::micro>(Clock::now() - start).count();
            if (!packet) throw std::runtime_error("Fixture motion is not encodable");
            uplink_bytes += packet->size(); ++uplink_packets;
            if (full) { full_bytes += packet->size(); ++full_packets; }
            const auto routed = Clock::now();
            if (!room.receive(player, *packet, motion.stamp)) throw std::runtime_error("Fixture motion was not admitted");
            route_us += std::chrono::duration<double, std::micro>(Clock::now() - routed).count();
        }
    }
    const auto motion_down = transport.bytes, motion_packets = transport.packets;
    auto paused = state; paused.paused = true;
    Pose freeze; freeze.epoch = state.epoch; freeze.level = state.level_hash; freeze.mesh = state.mesh_hash;
    freeze.vertices.resize(state.mesh->at("count").get<unsigned>());
    freeze.sequence = updates; freeze.stamp = 140.; paused.pause_sequence = updates;
    for (unsigned player = 1; player <= players; ++player) {
        freeze.player = static_cast<PlayerId>(player); paused.pause_pose = freeze;
        if (control(write_state(paused)).size() > max_control_size - 128) paused.pause_pose.reset();
        if (!room.receive(player, control({{"type", "state"}, {"state", write_state(paused)}}), 140.))
            throw std::runtime_error("Fixture pause was not admitted");
    }
    const auto seconds = updates / 30.;
    return {{"players", players}, {"packed_requested", packed}, {"updates_per_player", updates},
        {"scheduled_updates_per_second", 30}, {"encode_us_per_packet", encode_us / uplink_packets},
        {"route_us_per_packet", route_us / uplink_packets}, {"mean_payload_bytes", static_cast<double>(uplink_bytes) / uplink_packets},
        {"counted_motion_uplink_payload_bytes", uplink_bytes}, {"counted_motion_uplink_packets", uplink_packets},
        {"full_pose_packets", full_packets}, {"full_pose_payload_bytes", full_bytes},
        {"counted_motion_downlink_payload_bytes", motion_down}, {"counted_motion_downlink_packets", motion_packets},
        {"calculated_motion_downlink_application_bytes_s", (motion_down + motion_packets * activity_header_size) / seconds},
        {"calculated_authority_frame_downlink_application_bytes_s", 80 * 20 * players * players},
        {"counted_pause_downlink_payload_bytes", transport.reliable_bytes}, {"counted_pause_downlink_packets", transport.reliable_packets},
        {"scope", "in-process payload counters; activity envelopes calculated; no QUIC/UDP/IP or native update/render timing"}};
}

}

int main(int argc, char** argv) {
    try {
        Json cases = Json::array();
        if (argc == 2) {
            std::ifstream input(argv[1]); const auto captured = Json::parse(input);
            for (const auto& row : captured) {
                const auto state = read_state(row.at("state"));
                const auto bytes = row.at("packet").get<std::vector<std::uint8_t>>();
                const std::string_view packet{reinterpret_cast<const char*>(bytes.data()), bytes.size()};
                const auto motion = decode_motion(packet); const auto full = decode_pose(packet);
                if (!state || (motion ? !matches(*motion, *state) : !full || !matches(*full, *state)))
                    throw std::runtime_error("Captured state/packet mismatch");
                if (state->paused || state->menu) continue;
                for (const auto count : {3u, 8u}) for (const bool packed : {false, true}) {
                    auto result = measure(*state, motion.value_or(Motion{}), packed, count, full);
                    result["fixture"] = "captured native packet geometry; repeated in-process communication workload";
                    cases.push_back(std::move(result));
                }
            }
        } else if (argc == 1) {
            PlayerState state; state.level = "downtown_story_02.xml|player"; state.epoch = 1;
            state.mesh = Json{{"count", 56}, {"triangles", Json::array()}, {"capsules", Json::array()}};
            (*state.mesh)["node_names"] = Json::array({"NPivot"});
            for (unsigned node = 1; node < 56; ++node) (*state.mesh)["node_names"].push_back("FixtureNode" + std::to_string(node));
            state = *read_state(write_state(state));
            for (const auto amplitude : {3, 31, 127, 1023}) {
                Motion motion; motion.epoch = 1; motion.frame = motion.step = motion.divisions = 1; motion.direction = 1; motion.nodes = 56;
                for (unsigned node = 0; node < 40; ++node) {
                    const auto value = static_cast<int>(node % 3 + 1) * (amplitude / 3);
                    motion.corrections.push_back({static_cast<std::uint8_t>(node), {value / 4., -value / 4., .25}});
                }
                for (const auto count : {3u, 8u}) for (const bool packed : {false, true}) {
                    auto result = measure(state, motion, packed, count);
                    result["fixture"] = "synthetic 56-node/40-correction geometry; observed-size class, not captured native data";
                    result["residual_amplitude_quarters"] = amplitude; cases.push_back(std::move(result));
                }
            }
        } else throw std::runtime_error("Usage: multiplayer-relay-load-lab [captured-state-and-packets.json]");
        std::cout << cases.dump(2) << '\n';
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; return 1; }
}