// SPDX-License-Identifier: AGPL-3.0-only
#include "shrink.hpp"
#include <algorithm>
#include <format>

namespace circuit::test::soak {
namespace {
// The parts of an NBT compound between its commas, and where they start.
std::vector<std::pair<std::size_t, std::size_t>> fields(std::string_view line) {
    std::vector<std::pair<std::size_t, std::size_t>> out;
    const auto open = line.find('{');
    if (open == line.npos) return out;
    int depth = 0;
    std::size_t from = open + 1;
    for (std::size_t i = open; i < line.size(); ++i) {
        const char c = line[i];
        if (c == '{' || c == '[') ++depth;
        if ((c == ',' && depth == 1) || ((c == '}' || c == ']') && --depth == 0)) {
            if (i > from) out.emplace_back(from, i - from);
            from = i + 1;
            if (!depth) break;
        }
    }
    return out;
}
} // namespace

Script shrink(Script script, Failure& failure, std::chrono::seconds limit) {
    const auto end = std::chrono::steady_clock::now() + limit;
    const auto wanted = failure.signature();
    const auto late = [&] { return std::chrono::steady_clock::now() >= end; };
    const bool ending = failure.line > script.lines.size();
    const auto fails = [&](const Script& candidate) {
        Tally ignored;
        try {
            auto now = play(candidate, ignored, ending);
            if (!now || now->signature() != wanted) return false;
            failure = *now;
            script = candidate;
            // What follows the failing line does not matter.
            if (failure.line && failure.line < script.lines.size()) script.lines.resize(failure.line);
            return true;
        } catch (const std::invalid_argument&) {
            return false;
        }
    };
    if (failure.line && failure.line < script.lines.size()) script.lines.resize(failure.line);
    // A tick that throws needs no comparisons, which take half of the time.
    const auto check = [&](std::uint32_t every, bool oracle) {
        auto other = script;
        other.every = every;
        other.oracle = oracle;
        return (script.every == every && script.oracle == oracle) || fails(other);
    };
    const bool oracle = script.oracle;
    if (!check(1000, false) && !check(1, false)) (void)check(1, oracle);
    for (bool again = true; again && !late();) {
        again = false;
        for (std::size_t size = std::max<std::size_t>(script.lines.size() / 2, 1); size && !late(); size /= 2)
            for (std::size_t at = script.lines.size(); at > 0 && !late();) {
                at = std::min(at, script.lines.size());
                const auto from = at > size ? at - size : 0;
                auto less = script;
                less.lines.erase(less.lines.begin() + static_cast<std::ptrdiff_t>(from), less.lines.begin() + static_cast<std::ptrdiff_t>(at));
                if (at > from && fails(less)) again = true;
                at = from;
            }
        for (std::size_t i = 1; i < script.lines.size(); ++i) // the same script
            if (script.lines[i].starts_with("wait ") && script.lines[i - 1].starts_with("wait ")) {
                script.lines[i - 1] = std::format("wait {}", std::stoi(script.lines[i - 1].substr(5)) + std::stoi(script.lines[i].substr(5)));
                script.lines.erase(script.lines.begin() + static_cast<std::ptrdiff_t>(i--));
            }
        for (std::size_t i = 0; i < script.lines.size() && !late(); ++i) {
            if (script.lines[i].starts_with("wait ")) {
                for (int n = std::stoi(script.lines[i].substr(5)); n > 1 && !late();) {
                    auto less = script;
                    int shorter = n / 2;
                    less.lines[i] = std::format("wait {}", shorter);
                    if (!fails(less)) {
                        shorter = n - 1;
                        less = script;
                        less.lines[i] = std::format("wait {}", shorter);
                        if (!fails(less)) break;
                    }
                    again = true;
                    if (i >= script.lines.size()) break;
                    n = shorter;
                }
                continue;
            }
            for (auto parts = fields(script.lines[i]); !parts.empty() && !late(); parts.pop_back()) {
                auto [from, length] = parts.back();
                auto less = script;
                auto& line = less.lines[i];
                if (line[from + length] == ',') ++length;
                else if (line[from - 1] == ',') --from, ++length;
                line.erase(from, length);
                if (fails(less)) again = true;
                if (i >= script.lines.size()) break;
            }
        }
    }
    (void)check(1, true);
    return script;
}
} // namespace circuit::test::soak
