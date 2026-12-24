// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/gameplay/sequence_hash.hpp>
#include <bit>
#include <cmath>
#include <vector>

namespace circuit::gameplay {
SequenceIdHash sequence_id_hash(std::string_view id) {
    constexpr std::array<std::array<int, 4>, 4> shifts{{{7, 12, 17, 22}, {5, 9, 14, 20}, {4, 11, 16, 23}, {6, 10, 15, 21}}};
    static const auto sines = [] {
        std::array<std::uint32_t, 64> table{};
        for (int i = 0; i < 64; ++i)
            table[static_cast<std::size_t>(i)] = static_cast<std::uint32_t>(std::floor(std::abs(std::sin(i + 1.)) * 4294967296.));
        return table;
    }();
    std::vector<std::uint8_t> message(id.begin(), id.end());
    message.push_back(0x80);
    while (message.size() % 64 != 56) message.push_back(0);
    const auto bits = static_cast<std::uint64_t>(id.size()) * 8;
    for (int i = 0; i < 8; ++i) message.push_back(static_cast<std::uint8_t>(bits >> (8 * i)));

    std::array<std::uint32_t, 4> state{0x67452301u, 0xefcdab89u, 0x98badcfeu, 0x10325476u};
    for (std::size_t block = 0; block < message.size(); block += 64) {
        std::array<std::uint32_t, 16> words{};
        for (std::size_t i = 0; i < 64; ++i) words[i / 4] |= std::uint32_t{message[block + i]} << (8 * (i % 4));
        auto [a, b, c, d] = state;
        for (std::uint32_t i = 0; i < 64; ++i) {
            std::uint32_t mixed{}, word{};
            switch (i / 16) {
            case 0: mixed = (b & c) | (~b & d); word = i; break;
            case 1: mixed = (d & b) | (~d & c); word = (5 * i + 1) % 16; break;
            case 2: mixed = b ^ c ^ d; word = (3 * i + 5) % 16; break;
            default: mixed = c ^ (b | ~d); word = 7 * i % 16; break;
            }
            const auto turned = b + std::rotl(a + mixed + sines[i] + words[word], shifts[i / 16][i % 4]);
            a = d;
            d = c;
            c = b;
            b = turned;
        }
        state[0] += a;
        state[1] += b;
        state[2] += c;
        state[3] += d;
    }
    SequenceIdHash hash{};
    for (std::size_t i = 0; i < 16; ++i)
        hash[i / 8] = hash[i / 8] << 8 | ((state[i / 4] >> (8 * (i % 4))) & 0xff);
    return hash;
}
} // namespace circuit::gameplay
