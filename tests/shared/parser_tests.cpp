#include "gameplay/hunter.hpp"
#include "replication/replication.hpp"
#include "room.hpp"
#include "../test.hpp"

#include <array>
#include <random>

using namespace multiplayer;

namespace {

void exercise(std::string_view data) {
    if (data.starts_with('J')) {
        if (const auto value = read_control(data); value && value->contains("state")) {
            static_cast<void>(read_state(value->at("state")));
        }
    } else {
        static_cast<void>(decode_pose(data));
        static_cast<void>(decode_motion(data));
        static_cast<void>(read_hunter_sample(data));
    }
}

void parser_corpus() {
    std::mt19937 random(7471);
    constexpr std::array prefixes{"J", "VMP1", "VMP2", "VMS1", "VMS2", "VHS1"};
    for (const std::string_view prefix : prefixes) exercise(prefix);

    auto valid = control({{"type", "state"}, {"state", write_state(PlayerState{})}});
    for (size_t size = 0; size < valid.size(); ++size) exercise(std::string_view(valid).substr(0, size));

    for (unsigned i = 0; i < 20000; ++i) {
        auto bytes = std::string(prefixes[random() % prefixes.size()]);
        const auto length = random() % 512;
        for (size_t pos = 0; pos < length; ++pos) bytes += static_cast<char>(random() & 255);
        exercise(bytes);
        auto mutation = valid;
        mutation[random() % mutation.size()] = static_cast<char>(random() & 255);
        exercise(mutation);
    }
}

void pause_state_is_optional_and_validated() {
    PlayerState player;
    player.level = "downtown_story_01.xml|player";
    auto packet = write_state(player);
    CHECK(!packet.contains("paused") && !read_state(packet)->paused);
    player.paused = true;
    CHECK(read_state(write_state(player))->paused);
    for (const auto invalid : {Json("true"), Json(1), Json(nullptr)}) {
        packet["paused"] = invalid;
        CHECK(!read_state(packet));
    }
    player.level.clear();
    CHECK(!read_state(write_state(player)));
    player.menu = true;
    CHECK(!read_state(write_state(player)));
}

}

int main() { return run_tests({parser_corpus, pause_state_is_optional_and_validated}); }