// SPDX-License-Identifier: AGPL-3.0-only
#include "functions.hpp"
#include <circuit/data/packs.hpp>
#include <circuit/evidence/content.hpp>
#include <circuit/evidence/trace_format.hpp>
#include <circuit/gameplay/world_types.hpp>
#include <circuit/protocol/codec.hpp>
#include <circuit/protocol/content.hpp>
#include <algorithm>
#include <charconv>
#include <cstdlib>
#include <format>
#include <optional>
#include <ranges>
#include <utility>
#include <variant>

namespace circuit::server {
using namespace contracts;
namespace {
using Words = std::vector<std::string_view>;

// Additional resource limits for operator-supplied command programs.
constexpr std::size_t max_depth = 32, max_steps = 4096, max_source_steps = 65536;
constexpr std::size_t max_writes = 32768;

struct Axis {
    std::int32_t value{};
    bool relative{};

    bool parse(std::string_view token) {
        relative = token.starts_with('~');
        if (relative) token.remove_prefix(1);
        if (token.empty()) return relative;
        const auto [end, ec] = std::from_chars(token.data(), token.data() + token.size(), value);
        return ec == std::errc{} && end == token.data() + token.size();
    }

    bool resolve(std::int32_t& target) const {
        const auto n = std::int64_t{value} + (relative ? target : 0);
        if (!std::in_range<std::int32_t>(n)) return false;
        target = static_cast<std::int32_t>(n);
        return true;
    }
};

struct Position {
    Axis x, y, z;

    bool parse(std::span<const std::string_view> args, const VersionBundle& bundle) {
        return x.parse(args[0]) && y.parse(args[1]) && z.parse(args[2]) &&
               (y.relative || bundle.world.contains_y(y.value)) &&
               within_border(BlockPos{x.relative ? 0 : x.value, 0, z.relative ? 0 : z.value});
    }

    bool resolve(BlockPos& at, const VersionBundle& bundle) const {
        return x.resolve(at.x) && y.resolve(at.y) && z.resolve(at.z) && within_border(at) && bundle.world.contains_y(at.y);
    }
};

struct Box {
    BlockPos low, high;
    std::uint32_t state;
    std::size_t volume;

    bool enqueue(CommandQueue& queue, bool placement) const {
        const auto first = queue.next_admission();
        for (auto y = low.y; y <= high.y; ++y) {
            for (auto z = low.z; z <= high.z; ++z) {
                for (auto x = low.x; x <= high.x; ++x) {
                    if (!queue.admit(SetBlock{{x, y, z}, state, {}, placement})) {
                        for (auto id = first; id < queue.next_admission(); ++id) queue.cancel(id);
                        return false;
                    }
                }
            }
        }
        return true;
    }
};

struct Placement {
    Position from, to;
    std::uint32_t state{};
    bool fill{};

    std::optional<Box> resolve(BlockPos origin, const VersionBundle& bundle) const {
        auto a = origin, b = origin;
        if (!from.resolve(a, bundle) || !to.resolve(b, bundle)) return {};
        const BlockPos low{std::min(a.x, b.x), std::min(a.y, b.y), std::min(a.z, b.z)};
        const BlockPos high{std::max(a.x, b.x), std::max(a.y, b.y), std::max(a.z, b.z)};
        const auto volume = std::int64_t{high.x - low.x + 1} * (high.z - low.z + 1) * (high.y - low.y + 1);
        if (volume > static_cast<std::int64_t>(max_writes)) return {};
        return Box{low, high, state, static_cast<std::size_t>(volume)};
    }
};

std::optional<Placement> parse_placement(std::span<const std::string_view> args, const VersionBundle& bundle) {
    if (args.empty()) return {};
    Placement result;
    result.fill = args.front() == "fill";
    if ((!result.fill && args.front() != "setblock") || args.size() != (result.fill ? 8u : 5u)) return {};
    if (!result.from.parse(args.subspan(1, 3), bundle)) return {};
    if (result.fill) {
        if (!result.to.parse(args.subspan(4, 3), bundle)) return {};
        // A mixed absolute and relative extent depends on the caller.
        const auto span = [](Axis a, Axis b) -> std::int64_t {
            if (a.relative != b.relative) return 1;
            return std::min<std::int64_t>(max_writes + 1, std::abs(std::int64_t{a.value} - b.value) + 1);
        };
        const auto& a = result.from;
        const auto& b = result.to;
        if (std::cmp_greater(span(a.x, b.x) * span(a.y, b.y) * span(a.z, b.z), max_writes)) return {};
    } else {
        result.to = result.from;
    }

    const auto* mapping = evidence::ContentMapping::for_game_version(bundle.schema.content_release);
    const auto* tables = protocol::ContentTables::for_protocol(bundle.protocol);
    if (!mapping || !tables) return {};
    const bool placement = bundle.rules && bundle.rules->id == player_rules;
    auto name = std::string(args.back());
    if (!name.contains(':')) name.insert(0, "minecraft:");
    auto block = mapping->block(name);
    if (!block && placement) {
        // Complete only these placement states from the selected protocol's
        // palette. Keep transient piston parts and trace notation explicit.
        static constexpr std::string_view defaults[]{
            "minecraft:chest", "minecraft:comparator", "minecraft:hopper", "minecraft:lever",
            "minecraft:observer", "minecraft:piston", "minecraft:redstone_lamp", "minecraft:redstone_wire",
            "minecraft:repeater", "minecraft:sticky_piston", "minecraft:trapped_chest", "minecraft:water", "minecraft:wheat",
        };
        const auto spec = evidence::parse_state(name);
        if (!spec || std::ranges::find(defaults, spec->id) == std::end(defaults)) return {};
        const auto state = tables->state_id(spec->id, spec->properties);
        if (!state) return {};
        const auto full = tables->notation(*state);
        if (!full) return {};
        block = mapping->block(*full);
    }
    if (!block) return {};
    result.state = block->raw();
    return result;
}

std::optional<std::string> function_name(std::string_view id) {
    if (!protocol::valid_identifier(id) || id.starts_with(':')) return {};
    const auto split = id.find(':');
    const auto path = split == std::string_view::npos ? id : id.substr(split + 1);
    if (path.starts_with('/') || path.ends_with('/') || path.contains("//")) return {};
    for (auto part : std::views::split(path, '/')) {
        const std::string_view component(part.begin(), part.end());
        if (component == "." || component == "..") return {};
    }
    auto result = split == std::string_view::npos ? "minecraft:" + std::string(id) : std::string(id);
    if (result.size() > 256) return {};
    return result;
}

using Step = std::variant<Placement, std::size_t>; // a placement or a callee index

struct Program {
    std::vector<Step> steps;
    std::size_t work{}, depth{1};
    std::string error;

    void reject(std::size_t line, std::string_view reason) {
        if (error.empty()) error = std::format("line {} {}", line, reason);
    }
};
} // namespace

Words command_words(std::string_view text) {
    Words words;
    while (!text.empty()) {
        const auto start = text.find_first_not_of(' ');
        if (start == std::string_view::npos) break;
        text.remove_prefix(start);
        const auto end = text.find(' ');
        words.push_back(text.substr(0, end));
        if (end == std::string_view::npos) break;
        text.remove_prefix(end);
    }
    return words;
}

bool enqueue_placement(std::span<const std::string_view> args, BlockPos origin, const VersionBundle& bundle, CommandQueue& queue) {
    const auto op = parse_placement(args, bundle);
    if (!op) return false;
    const auto box = op->resolve(origin, bundle);
    return box && box->enqueue(queue, bundle.rules && bundle.rules->id == player_rules);
}

struct Functions::Index {
    std::int32_t protocol{};
    std::string rules, fingerprint;
    std::map<std::string, std::size_t> ids;
    std::vector<Program> programs;
    std::vector<std::string> notes;
    std::size_t available{};
};

Functions Functions::compile(const VersionBundle& bundle, const data::DataPacks& packs) {
    const auto* sources = packs.resources("function");
    if (!sources) return {};
    auto index = std::make_shared<Index>();
    index->protocol = bundle.protocol;
    index->rules = bundle.rules ? bundle.rules->id : std::string_view{};
    index->fingerprint = packs.fingerprint();
    for (const auto& [name, source] : *sources) {
        if (!function_name(name)) {
            index->notes.emplace_back("ignored invalid function resource path");
            continue;
        }
        index->ids.emplace(name, index->ids.size());
    }
    index->programs.resize(index->ids.size());
    struct Dependency {
        std::size_t pending{};
        std::vector<std::pair<std::size_t, std::size_t>> callers;
    };
    std::vector<Dependency> dependencies(index->ids.size());
    auto budget = max_source_steps;
    for (const auto& [name, i] : index->ids) {
        auto& program = index->programs[i];
        const auto& source = sources->at(name);
        if (source.contains('\0') || !protocol::utf16_units(source)) {
            program.error = "invalid UTF-8 or embedded NUL";
            continue;
        }
        std::size_t line = 0;
        for (auto part : std::views::split(source, '\n')) {
            ++line;
            std::string_view text(part.begin(), part.end());
            if (text.ends_with('\r')) text.remove_suffix(1);
            if (text.size() > 1024) {
                program.reject(line, "exceeds the line limit");
                break;
            }
            auto words = command_words(text);
            if (words.empty() || words.front().starts_with('#')) continue;
            if (!budget || program.steps.size() == max_steps) {
                program.reject(line, "exceeds the source instruction limit");
                break;
            }
            --budget;
            if (words.size() == 2 && words.front() == "function") {
                const auto id = function_name(words[1]);
                const auto call = id ? index->ids.find(*id) : index->ids.end();
                if (call == index->ids.end()) {
                    program.reject(line, "references an unknown function");
                    break;
                }
                program.steps.emplace_back(call->second);
                ++dependencies[i].pending;
                dependencies[call->second].callers.emplace_back(i, line);
            } else if (auto placement = parse_placement(words, bundle)) {
                program.steps.emplace_back(*placement);
            } else {
                program.reject(line, "uses an unsupported or malformed command");
                break;
            }
        }
        program.work = program.steps.size();
    }

    // Resolve all incoming edges once, including repeated calls. A remaining
    // dependency reaches a cycle. No recursive expansion or call stack is
    // needed to reject cyclic or exponentially growing pack input.
    std::vector<std::size_t> ready;
    for (std::size_t i = 0; i < dependencies.size(); ++i)
        if (!dependencies[i].pending) ready.push_back(i);
    while (!ready.empty()) {
        const auto i = ready.back();
        ready.pop_back();
        const auto& child = index->programs[i];
        for (auto [caller, line] : dependencies[i].callers) {
            auto& parent = index->programs[caller];
            if (!child.error.empty()) parent.reject(line, "calls a rejected function");
            else if (child.depth >= max_depth) parent.reject(line, "exceeds the call depth limit");
            else if (child.work > max_steps - parent.work) parent.reject(line, "exceeds the expanded instruction limit");
            else {
                parent.work += child.work;
                parent.depth = std::max(parent.depth, child.depth + 1);
            }
            if (!--dependencies[caller].pending) ready.push_back(caller);
        }
    }
    for (const auto& [name, i] : index->ids) {
        auto& program = index->programs[i];
        if (dependencies[i].pending && program.error.empty()) program.error = "recursive function chain";
        if (program.error.empty()) ++index->available;
        else index->notes.push_back(std::format("function {} disabled ({})", name, program.error));
    }
    Functions result;
    result.index_ = std::move(index);
    return result;
}

std::size_t Functions::size() const noexcept { return index_ ? index_->available : 0; }

std::span<const std::string> Functions::notes() const noexcept {
    if (!index_) return {};
    return index_->notes;
}

std::expected<std::size_t, std::string> Functions::enqueue(
    std::string_view name, BlockPos origin, const VersionBundle& bundle, std::string_view fingerprint,
    const std::map<std::string, std::int32_t>& rules, CommandQueue& queue) const {
    const auto id = function_name(name);
    if (!index_ || !id) return std::unexpected("Unknown function.");
    if (!bundle.rules || index_->rules != bundle.rules->id || index_->protocol != bundle.protocol ||
        index_->fingerprint != fingerprint) return std::unexpected("Function data does not match the active world.");
    const auto it = index_->ids.find(*id);
    if (it == index_->ids.end()) return std::unexpected("Unknown function.");
    const auto& root = index_->programs[it->second];
    if (!root.error.empty()) return std::unexpected(std::format("Function {} disabled ({}).", *id, root.error));
    const auto chain = gameplay::game_rule_value(bundle, rules, "maxCommandChainLength");
    if (std::cmp_greater(root.work, chain)) return std::unexpected("Function exceeds the command chain limit.");
    const auto limit = gameplay::game_rule_value(bundle, rules, "commandModificationBlockLimit");
    std::vector<Box> writes;
    std::size_t total{};
    const auto collect = [&](const auto& self, const Program& program) -> bool {
        for (const auto& step : program.steps) {
            if (const auto* call = std::get_if<std::size_t>(&step)) {
                if (!self(self, index_->programs[*call])) return false;
            } else {
                const auto& op = std::get<Placement>(step);
                const auto box = op.resolve(origin, bundle);
                if (!box || box->volume > max_writes - total || (op.fill && std::cmp_greater(box->volume, limit))) return false;
                writes.push_back(*box);
                total += box->volume;
            }
        }
        return true;
    };
    if (!collect(collect, root)) return std::unexpected("Function has an invalid position or exceeds the block limit.");
    if (queue.next_admission() > INT64_MAX - total) return std::unexpected("Function admission counter exhausted.");
    if (!total) return 0;
    // Keep the caller's pending commands and sequence intact on failure.
    const bool placement = bundle.rules->id == player_rules;
    if (total == 1) {
        if (!writes.front().enqueue(queue, placement)) return std::unexpected("Function does not fit the command queue.");
        return total;
    }
    auto staged = queue;
    for (const auto& box : writes)
        if (!box.enqueue(staged, placement)) return std::unexpected("Function does not fit the command queue.");
    queue = std::move(staged);
    return total;
}

} // namespace circuit::server
