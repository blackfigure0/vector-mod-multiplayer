#include "protocol.hpp"

#include <algorithm>
#include <cmath>
#include <ranges>
#include <set>
#include <stdexcept>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

namespace multiplayer {
namespace {

#include "unicode_ranges.inc"

bool in_ranges(char32_t point, std::span<const std::pair<char32_t, char32_t>> ranges) {
    const auto next = std::ranges::upper_bound(ranges, point, {}, &std::pair<char32_t, char32_t>::first);
    return next != ranges.begin() && point <= std::prev(next)->second;
}

std::optional<std::vector<std::pair<char32_t, std::size_t>>> text_points(std::string_view text) {
    std::vector<std::pair<char32_t, std::size_t>> points;
    for (std::size_t i = 0; i < text.size();) {
        const auto start = i;
        const auto first = static_cast<unsigned char>(text[i++]);
        char32_t point = first;
        if (first >= 0x80) {
            unsigned length = first >= 0xf0 ? 4 : first >= 0xe0 ? 3 : 2;
            if (first < 0xc2 || first > 0xf4 || text.size() - start < length) {
                return {};
            }
            point = first & (0x7f >> length);
            for (unsigned continuation = 1; continuation < length; ++continuation) {
                const auto byte = static_cast<unsigned char>(text[i++]);
                if ((byte & 0xc0) != 0x80) {
                    return {};
                }
                point = (point << 6) | (byte & 0x3f);
            }
            if ((length == 3 && point < 0x800) || (length == 4 && point < 0x10000)
                || point > 0x10ffff || (point >= 0xd800 && point <= 0xdfff)) {
                return {};
            }
        }
        points.emplace_back(point, start);
    }
    return points;
}

std::optional<std::string> compose_nfc(std::string_view value) {
#ifdef _WIN32
    if (std::ranges::all_of(value, [](unsigned char byte) { return byte < 128; })) {
        return std::string(value);
    }

    wchar_t input[768]{}, normalized[768]{};
    const auto in = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(),
                                        static_cast<int>(value.size()), input, 768);
    if (!in) {
        return {};
    }
    const auto count = NormalizeString(NormalizationC, input, in, normalized, 768);
    if (count <= 0) {
        return {};
    }
    char output[3072]{};
    const auto bytes = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, normalized, count,
                                           output, sizeof(output), nullptr, nullptr);
    if (bytes <= 0) {
        return {};
    }
    return std::string(output, static_cast<std::size_t>(bytes));
#else
    return std::string(value);
#endif
}

bool node_name(std::string_view value) noexcept {
    return !value.empty() && value.size() <= 64 && std::ranges::all_of(value, [](unsigned char c) {
        return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')
            || c == '_' || c == '-';
    });
}

}

std::optional<Json> parse_json(std::string_view data, std::size_t max_size) {
    if (data.empty() || data.size() > max_size) {
        return {};
    }
    using Event = Json::parse_event_t;
    std::vector<std::set<std::string>> keys;
    const auto check = [&keys](int depth, Event event, Json& parsed) {
        if (depth > 24) {
            throw std::invalid_argument("JSON nesting limit");
        }
        if (event == Event::object_start) {
            keys.emplace_back();
        } else if (event == Event::key && !keys.back().insert(parsed.get<std::string>()).second) {
            throw std::invalid_argument("Duplicate JSON key");
        } else if (event == Event::object_end) {
            keys.pop_back();
        }
        return true;
    };
    try {
        return Json::parse(data.begin(), data.end(), check);
    } catch (const Json::exception&) {
        return {};
    } catch (const std::invalid_argument&) {
        return {};
    }
}

std::optional<Json> read_control(std::string_view data) {
    if (!data.starts_with('J')) {
        return {};
    }
    auto message = parse_json(data.substr(1), max_control_size - 1);
    if (!message || !message->is_object()) {
        return {};
    }
    return message;
}

std::string control(const Json& message) {
    auto data = 'J' + message.dump(-1, ' ', true);
    if (!message.is_object() || data.size() > max_control_size) {
        throw std::invalid_argument("Invalid control message");
    }
    return data;
}

std::optional<std::uint32_t> integer(const Json& value, std::uint32_t maximum) {
    if (!value.is_number_integer()) {
        return {};
    }
    if (value.is_number_unsigned()) {
        const auto number = value.get<std::uint64_t>();
        if (number <= maximum) {
            return static_cast<std::uint32_t>(number);
        }
        return {};
    }
    const auto number = value.get<std::int64_t>();
    if (number >= 0 && number <= maximum) {
        return static_cast<std::uint32_t>(number);
    }
    return {};
}

std::optional<double> number(const Json& value) {
    if (value.is_number()) {
        const auto result = value.get<double>();
        if (std::isfinite(result)) {
            return result;
        }
    }
    return {};
}

std::optional<std::string> nickname(std::string_view value) {
    if (value.empty() || value.size() > max_control_size) {
        return {};
    }
    const auto source = text_points(value);
    if (!source) {
        return {};
    }
    const auto space = [](const auto& point) { return in_ranges(point.first, whitespace); };
    const auto left = std::ranges::find_if_not(*source, space);
    const auto right = std::ranges::find_if_not(*source | std::views::reverse, space).base();
    if (left == source->end() || right - left > 192) {
        return {};
    }
    const auto end = right == source->end() ? value.size() : right->second;
    const auto normalized = compose_nfc(value.substr(left->second, end - left->second));
    if (!normalized) {
        return {};
    }
    const auto points = text_points(*normalized);
    if (!points || points->empty() || points->size() > 24
        || std::ranges::any_of(*points, [](const auto& point) { return in_ranges(point.first, excluded); })) {
        return {};
    }
    return normalized;
}

bool valid_appearance(unsigned code) noexcept {
    constexpr unsigned body_mask = 3;
    constexpr unsigned hunter = 1;
    constexpr unsigned helper = 2;
    constexpr unsigned cap = 4;
    constexpr unsigned shirt = 8;
    constexpr unsigned alternate_shirt = 16;
    constexpr unsigned shorts = 32;
    constexpr unsigned scarf = 64;
    constexpr unsigned optional_layers = cap | shirt | alternate_shirt | shorts | scarf;
    constexpr unsigned tops = shirt | alternate_shirt;
    if (code & ~(body_mask | optional_layers)) return false;
    const auto body = code & body_mask;
    const auto layers = code & optional_layers;
    if ((layers & tops) == tops) return false;
    if (body == hunter) return layers == 0;
    if (body == helper) return (layers & (cap | shirt)) == 0;
    return true;
}

bool blocked_level(std::string_view level) {
    std::string lower(level);
    std::ranges::transform(lower, lower.begin(), [](char c) {
        return c >= 'A' && c <= 'Z' ? static_cast<char>(c + ('a' - 'A')) : c;
    });
    const auto divider = lower.find('|');
    auto base = std::string_view(lower).substr(0, divider);
    if (base.ends_with(".xml")) {
        base.remove_suffix(4);
    }
    const auto actor = divider == std::string::npos ? std::string_view(lower)
                                                   : std::string_view(lower).substr(divider + 1);
    return base.ends_with("_hunter") || actor == "hunter";
}

std::optional<Json> normalize_mesh(const Json& mesh) {
    if (!mesh.is_object() || !mesh.contains("count") || !mesh.contains("triangles") || !mesh.contains("capsules")) {
        return {};
    }
    const auto count = integer(mesh["count"], max_vertices);
    const auto& triangles = mesh["triangles"];
    const auto& capsules = mesh["capsules"];
    if (!count || *count == 0 || !triangles.is_array() || !capsules.is_array()
        || triangles.size() > 1024 || capsules.size() > 1024) {
        return {};
    }
    for (const auto& triangle : triangles) {
        if (!triangle.is_array() || triangle.size() != 3 || !std::ranges::all_of(
                triangle, [count](const Json& index) { return integer(index, *count - 1).has_value(); })) {
            return {};
        }
    }
    auto checked = Json::array();
    for (const auto& capsule : capsules) {
        if (!capsule.is_array() || capsule.size() != 5
            || !integer(capsule[0], *count - 1) || !integer(capsule[1], *count - 1)) {
            return {};
        }
        auto entry = Json::array({capsule[0], capsule[1]});
        for (std::size_t i = 2; i < capsule.size(); ++i) {
            const auto dimension = number(capsule[i]);
            if (!dimension || std::abs(*dimension) > 1000 || (i == 2 && *dimension < 0)) {
                return {};
            }
            entry.push_back(*dimension);
        }
        checked.push_back(std::move(entry));
    }
    Json result{{"count", *count}, {"triangles", triangles}, {"capsules", std::move(checked)}};
    if (mesh.contains("node_names")) {
        const auto& nodes = mesh["node_names"];
        if (!nodes.is_array() || (!nodes.empty() && nodes.size() != *count)) {
            return {};
        }
        std::set<std::string_view> distinct;
        for (const auto& name : nodes) {
            if (!name.is_string()) {
                return {};
            }
            const auto& value = name.get_ref<const std::string&>();
            if (!node_name(value) || !distinct.insert(value).second) {
                return {};
            }
        }
        if (!nodes.empty()) {
            result["node_names"] = nodes;
        }
    }
    return result;
}

}