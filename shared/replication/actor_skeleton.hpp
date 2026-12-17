#pragma once

#include <algorithm>
#include <array>
#include <string_view>

namespace multiplayer {

inline constexpr std::array<std::string_view, 42> actor_skeleton{
    "NAnkle_1", "NAnkle_2", "NChest", "NChestF", "NChestS_1", "NChestS_2",
    "NElbow_1", "NElbow_2", "NFingertips_1", "NFingertips_2", "NHead", "NHeadF",
    "NHeadS_1", "NHeadS_2", "NHeel_1", "NHeel_2", "NHip_1", "NHip_2",
    "NKnee_1", "NKnee_2", "NKnucklesS_1", "NKnucklesS_2", "NKnuckles_1", "NKnuckles_2",
    "NNeck", "NPelvisF", "NPivot", "NShoulder_1", "NShoulder_2", "NStomach",
    "NStomachF", "NStomachS_1", "NStomachS_2", "NToeS_1", "NToeS_2", "NToeTip_1",
    "NToeTip_2", "NToe_1", "NToe_2", "NTop", "NWrist_1", "NWrist_2"
};
static_assert(std::ranges::is_sorted(actor_skeleton));

}