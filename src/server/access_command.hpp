// SPDX-License-Identifier: AGPL-3.0-only
#pragma once
#include "access.hpp"
#include <functional>

namespace circuit::server::access {
struct Subject {
    Uuid uuid;
    std::string name;
    std::string ip{};
    bool connected{};
};

struct Context {
    std::string source;
    Time now;
    std::uint8_t permission;
    std::uint8_t op_level;
    bool modern;
    bool offline;
    std::span<const Subject> players;
    std::function<std::vector<Subject>(std::string_view)> select;
};
struct Reply {
    std::string key;
    std::vector<std::string> arguments{};
    std::optional<std::int32_t> count{};
    bool error{};
};
struct Outcome {
    std::vector<Reply> replies;
    std::vector<Uuid> disconnect{};
    std::string reason{};
    bool permissions_changed{};
    bool recheck_whitelist{};
};

[[nodiscard]] bool manages(std::string_view root);
[[nodiscard]] std::uint8_t required(std::string_view root);
[[nodiscard]] Outcome run(Book&, const Context&, std::string_view line);

namespace detail {
[[nodiscard]] Outcome error(std::string key);
[[nodiscard]] std::vector<Subject> subjects(const Lists&, const Context&, std::string_view token);
[[nodiscard]] Outcome sanctions(Book&, const Context&, std::string_view verb, std::string_view target,
                                std::string_view tail);
} // namespace detail
} // namespace circuit::server::access
