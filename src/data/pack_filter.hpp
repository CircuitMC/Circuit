// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include <circuit/auth/json.hpp>
#include <cstddef>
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
    struct Pattern {
        struct Atom {
            char value; // zero matches any character of a resource identifier
            bool optional;
            bool repeat;
        };
        std::vector<Atom> atoms;
        bool start{}, end{};

        static std::expected<Pattern, std::string> compile(const auth::Json* expression);
        std::expected<bool, std::string> matches(std::string_view text, std::size_t& budget) const;
    };
    std::vector<Pattern> namespaces_, paths_;
};

} // namespace circuit::data
