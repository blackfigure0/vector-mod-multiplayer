#pragma once

#include <array>
#include <cstdint>
#include <limits>
#include <span>
#include <stdexcept>
#include <string>

#ifdef _WIN32
#include <windows.h>
#include <bcrypt.h>
#else
#include <openssl/evp.h>
#endif

namespace multiplayer {

inline std::string hex_bytes(std::span<const std::uint8_t> bytes) {
    constexpr char digits[] = "0123456789abcdef";
    std::string encoded;
    encoded.reserve(bytes.size() * 2);
    for (const auto byte : bytes) {
        encoded += digits[byte >> 4];
        encoded += digits[byte & 15];
    }
    return encoded;
}

inline std::string resource_sha256(std::span<const char> bytes) {
    std::array<std::uint8_t, 32> result{};
#ifdef _WIN32
    if (bytes.size() > (std::numeric_limits<ULONG>::max)()) throw std::length_error("SHA-256 input too large");
    BCRYPT_ALG_HANDLE algorithm{};
    if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0)
        throw std::runtime_error("Cannot initialize SHA-256");
    const auto status = BCryptHash(algorithm, nullptr, 0, reinterpret_cast<PUCHAR>(const_cast<char*>(bytes.data())),
                                   static_cast<ULONG>(bytes.size()), result.data(), static_cast<ULONG>(result.size()));
    BCryptCloseAlgorithmProvider(algorithm, 0);
    if (status < 0) throw std::runtime_error("Cannot calculate SHA-256");
#else
    unsigned length{};
    if (!EVP_Digest(bytes.data(), bytes.size(), result.data(), &length, EVP_sha256(), nullptr) || length != result.size())
        throw std::runtime_error("Cannot calculate SHA-256");
#endif
    return hex_bytes(result);
}

}