#pragma once

#include <stdexcept>
#include <string>
#include <string_view>

namespace multiplayer {

class CredentialError final : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

std::string read_login(std::string_view origin);
void save_login(std::string_view origin, std::string_view token);
void erase_login(std::string_view origin, std::string_view expected);

}