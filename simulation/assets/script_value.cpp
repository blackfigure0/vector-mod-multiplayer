#include "script_value.hpp"

#include <charconv>
#include <cmath>
#include <limits>
#include <optional>
#include <stdexcept>

namespace multiplayer::simulation {
namespace {

ScriptScalar literal(std::string_view value) {
    auto numeric = value;
    if (numeric.starts_with('+')) numeric.remove_prefix(1);
    if (value.find('.') == value.npos) {
        std::int32_t number{};
        const auto result = std::from_chars(numeric.data(), numeric.data() + numeric.size(), number);
        if (result.ec == std::errc{} && result.ptr == numeric.data() + numeric.size()) return number;
    } else {
        float number{};
        const auto result = std::from_chars(numeric.data(), numeric.data() + numeric.size(), number);
        if (result.ec == std::errc{} && result.ptr == numeric.data() + numeric.size() && std::isfinite(number)) return number;
    }
    return std::string(value);
}

std::optional<std::int32_t> leading_integer(std::string_view value) {
    if (value.find('.') != value.npos) return {};
    if (value.starts_with('+')) value.remove_prefix(1);
    std::int32_t number{};
    const auto result = std::from_chars(value.data(), value.data() + value.size(), number);
    return result.ec == std::errc{} ? std::optional(number) : std::nullopt;
}

class Expression {
public:
    Expression(std::string_view value, const ScriptResolver& resolver) : remaining_(value), resolver_(resolver) {}

    float evaluate() {
        const auto result = sum(0);
        whitespace();
        if (!remaining_.empty() || !std::isfinite(result)) throw std::invalid_argument("Invalid trigger expression result");
        return result;
    }

private:
    void whitespace() { while (!remaining_.empty() && remaining_.front() == ' ') remaining_.remove_prefix(1); }

    bool take(char token) {
        whitespace();
        if (!remaining_.starts_with(token)) return false;
        remaining_.remove_prefix(1);
        return true;
    }

    float sum(unsigned depth) {
        auto value = product(depth);
        for (;;) {
            if (take('+')) value += product(depth);
            else if (take('-')) value -= product(depth);
            else return value;
        }
    }

    float product(unsigned depth) {
        auto value = power(depth);
        for (;;) {
            if (take('*')) value *= power(depth);
            else if (take('/')) {
                const auto divisor = power(depth);
                if (divisor == 0) throw std::invalid_argument("Division by zero in trigger expression");
                value /= divisor;
            } else if (take('%')) {
                const auto divisor = power(depth);
                if (divisor == 0) throw std::invalid_argument("Remainder by zero in trigger expression");
                value = std::fmod(value, divisor);
            } else return value;
        }
    }

    float power(unsigned depth) {
        auto value = atom(depth);
        while (take('^')) value = static_cast<float>(std::pow(static_cast<double>(value), static_cast<double>(atom(depth))));
        return value;
    }

    float atom(unsigned depth) {
        if (depth > 64) throw std::invalid_argument("Trigger expression nesting limit");
        if (take('+')) return atom(depth + 1);
        if (take('-')) return -atom(depth + 1);
        if (take('(')) {
            const auto value = sum(depth + 1);
            if (!take(')')) throw std::invalid_argument("Unclosed trigger expression group");
            return value;
        }
        whitespace();
        const auto original = remaining_;
        std::size_t length{};
        unsigned bracket_depth{};
        while (length < remaining_.size()) {
            const auto token = remaining_[length];
            if (token == '[') ++bracket_depth;
            else if (token == ']') {
                if (bracket_depth == 0) throw std::invalid_argument("Invalid trigger query brackets");
                --bracket_depth;
            } else if (bracket_depth == 0 && (token == '+' || token == '-' || token == '*' || token == '/' ||
                       token == '%' || token == '^' || token == '(' || token == ')' || token == ' ')) break;
            ++length;
        }
        if (length == 0 || bracket_depth != 0) throw std::invalid_argument("Invalid trigger expression token");
        const auto token = original.substr(0, length);
        remaining_.remove_prefix(length);
        return script_number(token.starts_with('_') || token.starts_with('?') ? resolver_(token) : literal(token));
    }

    std::string_view remaining_;
    const ScriptResolver& resolver_;
};

}

ScriptVariable declare_script_variable(std::string_view value) {
    if (value.starts_with('?') || (value.starts_with('{') && value.ends_with('}')))
        return {std::int32_t{0}, std::string(value)};
    return {literal(value), {}};
}

ScriptScalar evaluate_script(std::string_view value, const ScriptResolver& resolver) {
    if (value.size() > 8192) throw std::invalid_argument("Trigger value length limit");
    if (value.starts_with('_') || value.starts_with('?')) return resolver(value);
    if (value.starts_with('{') && value.ends_with('}')) {
        value.remove_prefix(1); value.remove_suffix(1);
        return Expression(value, resolver).evaluate();
    }
    return literal(value);
}

float script_number(const ScriptScalar& value) {
    if (const auto* integer = std::get_if<std::int32_t>(&value)) return static_cast<float>(*integer);
    if (const auto* number = std::get_if<float>(&value)) return *number;
    throw std::invalid_argument("Trigger numeric operation on text: " + std::get<std::string>(value));
}

std::int32_t script_integer(const ScriptScalar& value) {
    if (const auto* integer = std::get_if<std::int32_t>(&value)) return *integer;
    if (const auto* text = std::get_if<std::string>(&value)) {
        if (const auto integer = leading_integer(*text)) return *integer;
    }
    const double number = script_number(value);
    if (!std::isfinite(number) || number < std::numeric_limits<std::int32_t>::min() || number > std::numeric_limits<std::int32_t>::max())
        throw std::invalid_argument("Trigger integer overflow");
    return static_cast<std::int32_t>(number);
}

std::string script_string(const ScriptScalar& value) {
    if (const auto* text = std::get_if<std::string>(&value)) return *text;
    if (const auto* integer = std::get_if<std::int32_t>(&value)) return std::to_string(*integer);
    char buffer[64];
    const auto result = std::to_chars(buffer, buffer + sizeof(buffer), std::get<float>(value));
    if (result.ec != std::errc{}) throw std::invalid_argument("Cannot format trigger value");
    return {buffer, result.ptr};
}

bool script_equal(const ScriptScalar& first, const ScriptScalar& second) {
    const auto* a = std::get_if<std::string>(&first);
    const auto* b = std::get_if<std::string>(&second);
    if (a || b) return a && b && *a == *b;
    return script_integer(first) == script_integer(second);
}

}