#pragma once

#include <iostream>
#include <stdexcept>
#include <string>

#define CHECK(...) do { \
    if (!(__VA_ARGS__)) throw std::runtime_error( \
        "line " + std::to_string(__LINE__) + ": " #__VA_ARGS__); \
} while (false)

inline int run_tests(std::initializer_list<void(*)()> cases) {
    int failures = 0;
    for (const auto test : cases) {
        try {
            test();
        } catch (const std::exception& error) {
            std::cerr << error.what() << '\n';
            ++failures;
        }
    }
    return failures ? 1 : 0;
}