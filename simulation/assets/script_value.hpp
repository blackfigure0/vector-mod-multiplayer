#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <variant>

namespace multiplayer::simulation {

using ScriptScalar = std::variant<std::int32_t, float, std::string>;
using ScriptResolver = std::function<ScriptScalar(std::string_view)>;

struct ScriptVariable {
    ScriptScalar scalar{std::int32_t{0}};
    std::string formula;
    bool operator==(const ScriptVariable&) const = default;
};

ScriptVariable declare_script_variable(std::string_view value);
ScriptScalar evaluate_script(std::string_view value, const ScriptResolver& resolver);
std::int32_t script_integer(const ScriptScalar& value);
float script_number(const ScriptScalar& value);
std::string script_string(const ScriptScalar& value);
bool script_equal(const ScriptScalar& first, const ScriptScalar& second);

}