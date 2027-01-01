// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/auth/json.hpp>
#include <bitset>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <string>
#include <string_view>
#include <vector>

namespace circuit::data {

// A pack's filter applies to lower packs only. As observed in both releases,
// namespaces and paths are tested independently across all block entries.
class PackFilter {
public:
    static std::expected<PackFilter, std::string> parse(const auth::Json& filter);
    [[nodiscard]] bool empty() const noexcept { return namespaces_.empty(); }
    std::expected<bool, std::string> blocks(std::string_view name, std::string_view path, std::size_t& budget) const;

private:
    // A search of an expression as a list of steps. Every position of the
    // text visits a step at most once, whatever the expression is.
    struct Pattern {
        struct Step {
            enum Kind : std::uint8_t { characters, fork, start, end, found } kind{};
            std::bitset<128> set{};
            std::uint16_t next{}, other{}; // other: the second way of a fork
        };
        std::vector<Step> steps;

        static std::expected<Pattern, std::string> compile(const auth::Json* expression);
        std::expected<bool, std::string> matches(std::string_view text, std::size_t& budget) const;
    };
    std::vector<Pattern> namespaces_, paths_;
};

} // namespace circuit::data
