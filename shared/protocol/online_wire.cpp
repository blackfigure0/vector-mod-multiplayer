#include "online_wire.hpp"

#include <algorithm>
#include <array>
#include <fstream>
#include <stdexcept>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#else
#include <openssl/rand.h>
#endif
#include "network/resource_hash.hpp"

namespace multiplayer {

std::string random_online_id() {
    std::array<uint8_t, 16> random{};
#ifdef _WIN32
    const bool generated = BCryptGenRandom(nullptr, random.data(), static_cast<ULONG>(random.size()),
                                            BCRYPT_USE_SYSTEM_PREFERRED_RNG) >= 0;
#else
    const bool generated = RAND_bytes(random.data(), static_cast<int>(random.size())) == 1;
#endif
    if (!generated) throw std::runtime_error("Cannot generate online server identity");
    return hex_bytes(random);
}

std::string online_sha256(std::string_view bytes) {
    return resource_sha256(bytes);
}

void verify_online_resource(const std::filesystem::path& path, std::string_view expected) {
    const auto size = std::filesystem::file_size(path);
    if (!size || size > 64u * 1024u * 1024u) throw std::runtime_error("Invalid online resource size");
    std::ifstream input(path, std::ios::binary);
    std::string bytes(static_cast<size_t>(size), '\0');
    if (!input.read(bytes.data(), static_cast<std::streamsize>(size)) || input.peek() != EOF)
        throw std::runtime_error("Cannot read online resource");
    if (online_sha256(bytes) != expected) throw std::runtime_error("Online resources do not match this client/server build");
}

bool valid_online_id(std::string_view value, size_t limit) noexcept {
    return !value.empty() && value.size() <= limit && std::ranges::all_of(value, [](char ch) {
        return (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '-';
    });
}

Json open_admission_hello(std::string_view player, unsigned appearance) {
    return {{"type", "online_hello"}, {"player", player}, {"a", appearance}, {"protocol", protocol_version},
            {"build", online_build}, {"resources", online_resources}};
}

}