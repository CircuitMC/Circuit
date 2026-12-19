// SPDX-License-Identifier: AGPL-3.0-only
#include <circuit/runtime/biome_seed.hpp>
#include <openssl/evp.h>
#include <array>
#include <bit>
#include <stdexcept>

namespace circuit::runtime {
std::int64_t hashed_world_seed(std::uint64_t seed) {
    // Both the hash input and the truncated digest use little-endian order.
    std::array<unsigned char, 8> input{};
    for (std::size_t i = 0; i < input.size(); ++i)
        input[i] = static_cast<unsigned char>(seed >> (8 * i));
    std::array<unsigned char, 32> digest{};
    unsigned int length = 0;
    if (EVP_Digest(input.data(), input.size(), digest.data(), &length, EVP_sha256(), nullptr) != 1 ||
        length != digest.size()) throw std::runtime_error("cannot hash the world seed");
    std::uint64_t value = 0;
    for (std::size_t i = 0; i < input.size(); ++i)
        value |= std::uint64_t{digest[i]} << (8 * i);
    return std::bit_cast<std::int64_t>(value);
}
} // namespace circuit::runtime
