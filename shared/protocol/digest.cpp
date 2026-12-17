#include "protocol.hpp"

#include <algorithm>
#include <bit>

namespace multiplayer {
namespace {

using Word = std::uint32_t;
constexpr std::array<Word, 8> iv{0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                                 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
constexpr unsigned perm[10][16] = {
    {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15},
    {14, 10, 4, 8, 9, 15, 13, 6, 1, 12, 0, 2, 11, 7, 5, 3},
    {11, 8, 12, 0, 5, 2, 15, 13, 10, 14, 3, 6, 7, 1, 9, 4},
    {7, 9, 3, 1, 13, 12, 11, 14, 2, 6, 5, 10, 4, 0, 15, 8},
    {9, 0, 5, 7, 2, 4, 10, 15, 14, 1, 11, 12, 6, 8, 3, 13},
    {2, 12, 6, 10, 0, 11, 8, 3, 4, 13, 7, 5, 15, 14, 1, 9},
    {12, 5, 1, 15, 14, 13, 4, 10, 0, 7, 6, 3, 9, 2, 8, 11},
    {13, 11, 7, 14, 12, 1, 3, 9, 5, 0, 15, 4, 8, 6, 2, 10},
    {6, 15, 14, 9, 11, 3, 0, 8, 12, 2, 13, 7, 1, 4, 10, 5},
    {10, 2, 8, 4, 7, 6, 1, 5, 15, 11, 9, 14, 3, 12, 13, 0}
};

void mix(Word& a, Word& b, Word& c, Word& d, Word x, Word y) noexcept {
    a += b + x;
    d = std::rotr(d ^ a, 16);
    c += d;
    b = std::rotr(b ^ c, 12);
    a += b + y;
    d = std::rotr(d ^ a, 8);
    c += d;
    b = std::rotr(b ^ c, 7);
}

void compress(std::array<Word, 8>& hash, std::string_view block, std::uint64_t count, bool final) noexcept {
    std::array<Word, 16> message{}, v{};
    for (std::size_t i = 0; i < block.size(); ++i) {
        message[i / 4] |= static_cast<Word>(static_cast<unsigned char>(block[i])) << (8 * (i % 4));
    }
    std::ranges::copy(hash, v.begin());
    std::ranges::copy(iv, v.begin() + 8);
    v[12] ^= static_cast<Word>(count);
    v[13] ^= static_cast<Word>(count >> 32);
    if (final) {
        v[14] = ~v[14];
    }
    for (const auto& p : perm) {
        mix(v[0], v[4], v[8],  v[12], message[p[0]],  message[p[1]]);
        mix(v[1], v[5], v[9],  v[13], message[p[2]],  message[p[3]]);
        mix(v[2], v[6], v[10], v[14], message[p[4]],  message[p[5]]);
        mix(v[3], v[7], v[11], v[15], message[p[6]],  message[p[7]]);
        mix(v[0], v[5], v[10], v[15], message[p[8]],  message[p[9]]);
        mix(v[1], v[6], v[11], v[12], message[p[10]], message[p[11]]);
        mix(v[2], v[7], v[8],  v[13], message[p[12]], message[p[13]]);
        mix(v[3], v[4], v[9],  v[14], message[p[14]], message[p[15]]);
    }
    for (std::size_t i = 0; i < hash.size(); ++i) {
        hash[i] ^= v[i] ^ v[i + 8];
    }
}

}

Digest digest(std::string_view data) noexcept {
    auto hash = iv;
    hash[0] ^= 0x01010010;
    std::uint64_t consumed = 0;
    while (data.size() > 64) {
        consumed += 64;
        compress(hash, data.substr(0, 64), consumed, false);
        data.remove_prefix(64);
    }
    compress(hash, data, consumed + data.size(), true);
    Digest result{};
    for (std::size_t i = 0; i < result.size(); ++i) {
        result[i] = static_cast<std::uint8_t>(hash[i / 4] >> (8 * (i % 4)));
    }
    return result;
}

}