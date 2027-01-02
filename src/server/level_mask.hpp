// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>

namespace circuit::server {

// A set of levels of one vertical line, by their index from the bottom.
template<int levels>
class BasicLevelMask {
public:
    static constexpr int capacity = levels; // a multiple of 64
    [[nodiscard]] static BasicLevelMask range(int from, int to) noexcept {
        BasicLevelMask result;
        for (int word = 0; word < capacity / 64; ++word) {
            const int low = std::clamp(from - word * 64, 0, 64), high = std::clamp(to - word * 64, 0, 64);
            if (low < high)
                result.words_[static_cast<std::size_t>(word)] =
                    (high == 64 ? ~std::uint64_t{} : (std::uint64_t{1} << high) - 1) & (~std::uint64_t{} << low);
        }
        return result;
    }
    void set(int i) noexcept { words_[static_cast<unsigned>(i) / 64] |= std::uint64_t{1} << (i % 64); }
    [[nodiscard]] bool test(int i) const noexcept { return words_[static_cast<unsigned>(i) / 64] >> (i % 64) & 1; }
    [[nodiscard]] bool any() const noexcept {
        std::uint64_t all{};
        for (const auto word : words_) all |= word;
        return all;
    }
    [[nodiscard]] BasicLevelMask without(const BasicLevelMask& other) const noexcept {
        BasicLevelMask result;
        for (std::size_t i = 0; i < words_.size(); ++i) result.words_[i] = words_[i] & ~other.words_[i];
        return result;
    }
    BasicLevelMask& operator|=(const BasicLevelMask& other) noexcept {
        for (std::size_t i = 0; i < words_.size(); ++i) words_[i] |= other.words_[i];
        return *this;
    }
    BasicLevelMask& operator&=(const BasicLevelMask& other) noexcept {
        for (std::size_t i = 0; i < words_.size(); ++i) words_[i] &= other.words_[i];
        return *this;
    }
    // The same levels counted from another one. Those below it must be clear.
    [[nodiscard]] BasicLevelMask from(int base) const noexcept {
        BasicLevelMask result;
        runs([&](int first, int last) { result |= range(first - base, last - base); });
        return result;
    }
    [[nodiscard]] int front() const noexcept { return next(0, 0); }
    // Call f(first, last) for each group of adjacent levels.
    template<class F> void runs(F&& f) const {
        for (int at = next(0, 0); at < capacity;) {
            const int end = next(at, ~std::uint64_t{});
            f(at, end);
            at = next(end, 0);
        }
    }
    // The levels of this set for which f(level) is true.
    template<class F> [[nodiscard]] BasicLevelMask where(F&& f) const {
        BasicLevelMask result;
        for (std::size_t word = 0; word < words_.size(); ++word) {
            const auto wanted = words_[word];
            if (!wanted) continue;
            const int first = static_cast<int>(word) * 64;
            std::uint64_t found{};
            for (int i = std::countr_zero(wanted), end = 64 - std::countl_zero(wanted); i < end; ++i)
                if (wanted >> i & 1) found |= std::uint64_t{f(first + i)} << i;
            result.words_[word] = found;
        }
        return result;
    }
    template<class F> void each(F&& f) const {
        for (std::size_t word = 0; word < words_.size(); ++word)
            for (auto bits = words_[word]; bits; bits &= bits - 1) f(static_cast<int>(word) * 64 + std::countr_zero(bits));
    }

private:
    std::array<std::uint64_t, capacity / 64> words_{};
    // The first set level from `at` on, or the first clear one.
    [[nodiscard]] int next(int at, std::uint64_t flip) const noexcept {
        if (at >= capacity) return capacity;
        auto word = static_cast<unsigned>(at) / 64;
        auto bits = (words_[word] ^ flip) & (~std::uint64_t{} << (at % 64));
        while (!bits) {
            if (++word == words_.size()) return capacity;
            bits = words_[word] ^ flip;
        }
        return static_cast<int>(word) * 64 + std::countr_zero(bits);
    }
};

using LevelMask = BasicLevelMask<384>; // one for each block of the highest world

// Levels of a chunk column, by its 4x4 tiles in Z,X order.
using TileLevels = std::array<LevelMask, 16>;
using BlockLevels = std::array<LevelMask, 256>;

} // namespace circuit::server
