// SPDX-License-Identifier: AGPL-3.0-only
#include "functions.hpp"
#include "structure_template.hpp"
#include <circuit/data/packs.hpp>
#include <circuit/evidence/content.hpp>
#include <circuit/evidence/trace_format.hpp>
#include <circuit/gameplay/world_types.hpp>
#include <circuit/protocol/codec.hpp>
#include <circuit/protocol/content.hpp>
#include <circuit/runtime/engine.hpp>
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
// Parse each external file at most once, including malformed resources.
// Bound the decoded index independently of the compressed pack limit.
constexpr std::size_t max_templates = 64, max_template_cells = 4 * max_writes;
// A command remains one instruction. Bound its straight-line work and
// storage separately, retaining the original two-modifier source budget.
constexpr std::size_t max_modifiers = 16, max_source_modifiers = max_source_steps * 2;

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

    unsigned relative_axes() const {
        return (x.relative ? 1u : 0u) | (y.relative ? 2u : 0u) | (z.relative ? 4u : 0u);
    }

    bool resolve(BlockPos& at, const WorldShape& shape) const {
        return x.resolve(at.x) && y.resolve(at.y) && z.resolve(at.z) && within_border(at) && shape.contains_y(at.y);
    }
};

struct Box {
    BlockPos low, high;
    std::uint32_t state;
    std::size_t volume;

    bool enqueue(CommandQueue& queue, bool placement, DimensionId level) const {
        const auto first = queue.next_admission();
        for (auto y = low.y; y <= high.y; ++y) {
            for (auto z = low.z; z <= high.z; ++z) {
                for (auto x = low.x; x <= high.x; ++x) {
                    if (!queue.admit(SetBlock{{x, y, z}, state, {}, placement}, level)) {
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

    std::optional<Box> resolve(BlockPos origin, const WorldShape& shape) const {
        auto a = origin, b = origin;
        if (!from.resolve(a, shape) || !to.resolve(b, shape)) return {};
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
    const bool placement = bundle.rules && has_player_rules(bundle.rules->id);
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

using Templates = std::map<std::string, PreparedTemplate>;

struct TemplatePlacement {
    // The immutable index owns both the program and the referenced map node.
    const PreparedTemplate* model;
    Position origin{{0, true}, {0, true}, {0, true}};
    TemplateRotation turn{};
    TemplateMirror mirror{};
};

std::expected<TemplatePlacement, std::string_view> parse_template(
    std::span<const std::string_view> args, const VersionBundle& bundle, const Templates& models) {
    if ((args.size() != 3 && (args.size() < 6 || args.size() > 10)) || args[1] != "template")
        return std::unexpected("expected template, name and optional placement arguments");
    const auto name = function_name(args[2]);
    const auto model = name ? models.find(*name) : models.end();
    if (model == models.end()) return std::unexpected("unknown or unsupported external template");
    TemplatePlacement op{&model->second};
    if (args.size() >= 6 && !op.origin.parse(args.subspan(3, 3), bundle))
        return std::unexpected("invalid template coordinates");
    if (args.size() >= 7) {
        if (args[6] == "clockwise_90") op.turn = TemplateRotation::clockwise_90;
        else if (args[6] == "180") op.turn = TemplateRotation::clockwise_180;
        else if (args[6] == "counterclockwise_90") op.turn = TemplateRotation::counterclockwise_90;
        else if (args[6] != "none") return std::unexpected("invalid template rotation");
    }
    if (args.size() >= 8) {
        if (args[7] == "front_back") op.mirror = TemplateMirror::front_back;
        else if (args[7] == "left_right") op.mirror = TemplateMirror::left_right;
        else if (args[7] != "none") return std::unexpected("invalid template mirror");
    }
    // Full integrity uses no random decisions. Check the spelling exactly so
    // a rounded input below one cannot turn into an unconditional placement.
    if (args.size() >= 9 && args[8] != "1" &&
        (!args[8].starts_with("1.") || args[8].find_first_not_of('0', 2) != std::string_view::npos))
        return std::unexpected("only full template integrity is supported");
    if (args.size() == 10) {
        std::int64_t seed;
        const auto end = args[9].data() + args[9].size();
        const auto parsed = std::from_chars(args[9].data(), end, seed);
        if (parsed.ec != std::errc{} || parsed.ptr != end) return std::unexpected("invalid template seed");
    }
    return op;
}

struct ScoreCondition {
    ScoreKey target;
    enum Test { matches, equal, less, greater, at_most, at_least } test{matches};
    std::optional<ScoreKey> other{};
    IntegerRange range{};

    static std::optional<ScoreCondition> parse(std::span<const std::string_view>& args) {
        const auto valid = [](std::string_view holder, std::string_view id) {
            return (valid_score_holder(holder) || valid_player_selector(holder, false)) && valid_score_objective(id);
        };
        if (args.size() < 6 || !valid(args[2], args[3])) return {};
        ScoreCondition out{{args[2], args[3]}};
        if (args[4] == "matches") {
            const auto range = IntegerRange::parse(args[5]);
            if (!range) return {};
            out.range = *range;
            args = args.subspan(6);
        } else {
            if (args.size() < 7 || !valid(args[5], args[6])) return {};
            if (args[4] == "=") out.test = equal;
            else if (args[4] == "<") out.test = less;
            else if (args[4] == ">") out.test = greater;
            else if (args[4] == "<=") out.test = at_most;
            else if (args[4] == ">=") out.test = at_least;
            else return {};
            out.other.emplace(args[5], args[6]);
            args = args.subspan(7);
        }
        return out;
    }

    std::expected<bool, std::string> evaluate(const Scoreboard& board, const ScoreSource& sender) const {
        const auto read = [&](const ScoreKey& key) {
            return board.get({resolve_score_holder(key.holder(), sender), key.objective()});
        };
        // Look up both objectives, even when the first has no score. A missing
        // record fails the predicate without materializing a zero.
        const auto left = read(target);
        const auto right = other ? read(*other) : ScoreResult{0};
        if ((!left && left.error() != ScoreError::missing_score) ||
            (!right && right.error() != ScoreError::missing_score))
            return std::unexpected("Unknown score holder or objective.");
        if (!left || !right) return false;
        switch (test) {
        case matches: return range.contains(*left);
        case equal: return *left == *right;
        case less: return *left < *right;
        case greater: return *left > *right;
        case at_most: return *left <= *right;
        case at_least: return *left >= *right;
        }
        return std::unexpected("Invalid score comparison.");
    }
};

struct EntityTest {
    std::string token;
};

struct ExecutionPlayer {
    std::string token;
    bool at, group;
};

struct Condition {
    Position pos;
    // A loaded-position check, block, dimension, score or online player test.
    std::variant<std::monostate, evidence::StateSpec, DimensionId, ScoreCondition, EntityTest> target;
    bool unless{};
};

using Ids = std::map<std::string, std::size_t>;
struct ScoreLine {
    std::string text;
};

using Modifier = std::variant<Position, Condition, ExecutionPlayer>;
struct Step {
    std::vector<Modifier> modifiers;
    // A terminal test, placement, function call, calendar command or score statement.
    std::variant<std::monostate, Placement, std::size_t, Calendar, TemplatePlacement, ScoreLine> action;
};

std::expected<Step, std::string_view> parse_step(std::string_view text, std::span<const std::string_view> args,
                                                const VersionBundle& bundle, const Ids& ids, const Templates& models) {
    Step step;
    if (args.empty()) return std::unexpected("empty command");
    if (args.front() == "execute") {
        args = args.subspan(1);
        while (!args.empty() && args.front() != "run") {
            if (step.modifiers.size() == max_modifiers) return std::unexpected("too many execute modifiers");
            if (args.front() == "as" || args.front() == "at") {
                if (!bundle.rules || bundle.rules->id != portal_rules || args.size() < 2 ||
                    !valid_execution_target(args[1], true))
                    return std::unexpected("expected an execution player under v15");
                const bool group = !valid_execution_target(args[1], false);
                step.modifiers.emplace_back(ExecutionPlayer{std::string(args[1]), args.front() == "at", group});
                args = args.subspan(2);
                continue;
            }
            if (args.front() == "positioned") {
                Position origin;
                if (args.size() < 4 || !origin.parse(args.subspan(1, 3), bundle))
                    return std::unexpected("invalid positioned coordinates");
                step.modifiers.emplace_back(origin);
                args = args.subspan(4);
                continue;
            }
            if (args.size() < 3 || (args.front() != "if" && args.front() != "unless"))
                return std::unexpected("expected as, at, positioned, if, unless or run");
            Condition condition;
            condition.unless = args.front() == "unless";
            if (args[1] == "entity") {
                if (!bundle.rules || bundle.rules->id != portal_rules || !valid_execution_target(args[2], true))
                    return std::unexpected("expected a player test under v15");
                condition.target = EntityTest{std::string(args[2])};
                args = args.subspan(3);
            } else if (args[1] == "score") {
                if (!bundle.rules || bundle.rules->id != portal_rules)
                    return std::unexpected("score conditions require the current player rules");
                auto predicate = ScoreCondition::parse(args);
                if (!predicate) return std::unexpected("invalid score condition");
                condition.target = std::move(*predicate);
            } else if (args[1] == "dimension") {
                auto name = std::string(args[2]);
                if (!name.contains(':')) name.insert(0, "minecraft:");
                const auto level = dimension_by_name(name);
                if (!level) return std::unexpected("unknown dimension");
                condition.target = *level;
                args = args.subspan(3);
            } else {
                const bool block = args[1] == "block";
                if ((!block && args[1] != "loaded") || args.size() < (block ? 6u : 5u) ||
                    !condition.pos.parse(args.subspan(2, 3), bundle))
                    return std::unexpected("invalid block or loaded condition");
                if (block) {
                    auto name = std::string(args[5]);
                    if (!name.contains(':')) name.insert(0, "minecraft:");
                    auto spec = evidence::parse_state(name);
                    const auto* tables = protocol::ContentTables::for_protocol(bundle.protocol);
                    if (!spec || !tables || !tables->state_id(spec->id, spec->properties))
                        return std::unexpected("unknown block or invalid predicate properties");
                    // The palette validates the input. Omitted properties
                    // must match every value, including non-default states.
                    condition.target = std::move(*spec);
                }
                args = args.subspan(block ? 6 : 5);
            }
            step.modifiers.emplace_back(std::move(condition));
            if (args.empty()) return step;
        }
        if (args.size() < 2) return std::unexpected("expected run and one command");
        args = args.subspan(1);
    }
    // Always parse the leaf, even when the guard will be false. Nothing
    // below this point can dispatch a new root or mutate session state.
    if (args.front() == "function") {
        if (args.size() != 2) return std::unexpected("expected one function name");
        auto id = args[1];
        const bool tag = id.starts_with('#');
        if (tag) id.remove_prefix(1);
        auto name = function_name(id);
        if (tag && name) name->insert(0, "#");
        const auto found = name ? ids.find(*name) : ids.end();
        if (found == ids.end()) return std::unexpected("references an unknown function");
        step.action = found->second;
    } else if (args.front() == "scoreboard") {
        if (!bundle.rules || bundle.rules->id != portal_rules)
            return std::unexpected("score statements require the current player rules");
        const auto tail = text.substr(static_cast<std::size_t>(args.front().data() - text.data()));
        // A compiled pack never captures the current roster.
        if (!valid_score_statement(tail))
            return std::unexpected("expected a valid scoreboard statement");
        step.action = ScoreLine{std::string(tail)};
    } else if (args.front() == "place") {
        const auto op = parse_template(args, bundle, models);
        if (!op) return std::unexpected(op.error());
        step.action = *op;
    } else if (args.front() == "time" || args.front() == "weather") {
        // Keep empty arguments so malformed separators are never hidden by
        // the tokenization of outer modifiers.
        const auto tail = text.substr(static_cast<std::size_t>(args.front().data() - text.data()));
        Words fields;
        for (auto field : std::views::split(tail, ' ')) fields.emplace_back(field.begin(), field.end());
        const auto parsed = parse_calendar(fields);
        if (!parsed) return std::unexpected("invalid calendar command");
        step.action = *parsed;
    } else if (auto placement = parse_placement(args, bundle)) {
        step.action = *placement;
    } else {
        return std::unexpected("uses an unsupported or malformed command");
    }
    return step;
}

struct Program {
    std::vector<Step> steps;
    std::size_t work{}, depth{1};
    std::string error;
    bool tag{};

    void reject(std::size_t line, std::string_view reason) {
        if (error.empty()) error = std::format("{} {} {}", tag ? "member" : "line", line, reason);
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

bool enqueue_placement(std::span<const std::string_view> args, BlockPos origin, const VersionBundle& bundle,
                       CommandQueue& queue, DimensionId level) {
    if (!valid_dimension(static_cast<std::uint8_t>(level)) ||
        (level != DimensionId::overworld && (!bundle.rules || bundle.rules->id != portal_rules))) return false;
    const auto op = parse_placement(args, bundle);
    if (!op) return false;
    const auto box = op->resolve(origin, bundle.shape(level));
    return box && box->enqueue(queue, bundle.rules && has_player_rules(bundle.rules->id), level);
}

struct Functions::Index {
    std::int32_t protocol{};
    std::string rules, fingerprint;
    Ids ids;
    Templates models;
    std::vector<Program> programs;
    std::vector<std::string> notes;
    std::size_t available{}, tags{};
};

Functions Functions::compile(const VersionBundle& bundle, const data::DataPacks& packs) {
    const auto* sources = packs.resources("function");
    const auto* templates = packs.resources("structure");
    const auto tags = packs.tags().find("function");
    if (!sources && !templates && tags == packs.tags().end()) return {};
    auto index = std::make_shared<Index>();
    index->protocol = bundle.protocol;
    index->rules = bundle.rules ? bundle.rules->id : std::string_view{};
    index->fingerprint = packs.fingerprint();
    if (templates) {
        std::size_t attempts{}, cells{};
        for (const auto& [name, bytes] : *templates) {
            if (++attempts > max_templates) {
                index->notes.emplace_back("external template count limit exceeded");
                break;
            }
            if (!function_name(name)) {
                index->notes.emplace_back("ignored invalid template resource path");
                continue;
            }
            auto model = prepare_template(bundle, bytes);
            if (!model) {
                index->notes.push_back(std::format("template {} disabled ({})", name, model.error()));
                continue;
            }
            if (model->cell_count() > max_template_cells - cells) {
                index->notes.push_back(std::format("template {} exceeds the decoded cell limit", name));
                continue;
            }
            cells += model->cell_count();
            index->models.emplace(name, std::move(*model));
        }
    }
    if (sources) {
        for (const auto& [name, source] : *sources) {
            if (!function_name(name)) {
                index->notes.emplace_back("ignored invalid function resource path");
                continue;
            }
            index->ids.emplace(name, index->ids.size());
        }
    }
    if (tags != packs.tags().end()) {
        for (const auto& [name, members] : tags->second)
            index->ids.emplace("#" + name, index->ids.size());
    }
    index->programs.resize(index->ids.size());
    struct Dependency {
        std::size_t pending{};
        std::vector<std::pair<std::size_t, std::size_t>> callers;
    };
    std::vector<Dependency> dependencies(index->ids.size());
    auto budget = max_source_steps, modifiers = max_source_modifiers;
    for (const auto& [name, i] : index->ids) {
        auto& program = index->programs[i];
        const auto append = [&](Step step, std::size_t line) {
            if (const auto* child = std::get_if<std::size_t>(&step.action)) {
                ++dependencies[i].pending;
                dependencies[*child].callers.emplace_back(i, line);
            }
            program.steps.push_back(std::move(step));
        };
        // Each tag is one program of calls in first-occurrence order.
        // Members share the caller's cycle, work and atomic admission checks.
        if (name.starts_with('#')) {
            program.tag = true;
            const auto* members = packs.ordered_tag("function", std::string_view(name).substr(1));
            if (!members || members->size() > max_steps) {
                program.error = "missing or oversized function tag";
                continue;
            }
            for (const auto& member : *members) {
                const auto child = index->ids.find(member);
                const auto line = program.steps.size() + 1;
                if (child == index->ids.end()) {
                    program.reject(line, "references an unknown function");
                    break;
                }
                Step step;
                step.action = child->second;
                append(std::move(step), line);
            }
            program.work = program.steps.size();
            continue;
        }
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
            auto step = parse_step(text, words, bundle, index->ids, index->models);
            if (!step) {
                program.reject(line, step.error());
                break;
            }
            if (step->modifiers.size() > modifiers) {
                program.reject(line, "exceeds the source modifier limit");
                break;
            }
            modifiers -= step->modifiers.size();
            append(std::move(*step), line);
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
        if (!program.error.empty()) index->notes.push_back(std::format("function {} disabled ({})", name, program.error));
        else if (program.tag) ++index->tags;
        else ++index->available;
    }
    Functions result;
    result.index_ = std::move(index);
    return result;
}

std::size_t Functions::size() const noexcept { return index_ ? index_->available : 0; }
std::size_t Functions::tag_count() const noexcept { return index_ ? index_->tags : 0; }

std::span<const std::string> Functions::notes() const noexcept {
    if (!index_) return {};
    return index_->notes;
}

namespace {
// A held or deferred batch can leave the queue empty while the read engine
// still exposes the previous tick. Require an unbroken run of pending IDs.
// A small movement or clock-only batch cannot have changed any blocks.
bool readable(const CommandSource& source, const CommandQueue& queue) {
    if (!source.settled || queue.next_admission() < *source.settled ||
        queue.next_admission() - *source.settled != queue.size() || queue.size() > 128) return false;
    if (!queue.size()) return true;
    auto pending = queue;
    for (const auto& command : pending.drain()) {
        const auto& body = command.body;
        if (!std::holds_alternative<PlayerMove>(body) && !std::holds_alternative<PlayerSneak>(body) &&
            !std::holds_alternative<PlayerResume>(body) && !std::holds_alternative<SetDayTime>(body) &&
            !std::holds_alternative<SetWeather>(body) && !std::holds_alternative<SetGameRule>(body) &&
            !std::holds_alternative<SetDifficulty>(body)) return false;
    }
    return true;
}

std::optional<bool> matches(const CommandSource& source, gameplay::BlockState actual, const evidence::StateSpec& block) {
    const auto* mapping = evidence::ContentMapping::for_game_version(source.bundle.schema.content_release);
    if (!mapping) return {};
    const auto state = evidence::parse_state(mapping->notation(actual));
    if (!state) return {};
    return state->id == block.id && std::ranges::all_of(block.properties, [&](const auto& pair) {
        return std::ranges::find(state->properties, pair) != state->properties.end();
    });
}

struct Frame {
    BlockPos origin;
    unsigned uncertain{};
    bool positioned{};
    const CommandPlayer* actor{};
    const CommandPlayer* at{};
};

// The plan owns all pending changes. It never edits the engine while
// evaluating a condition, or consults the live simulation for a prefix.
struct Plan {
    const CommandSource& source;
    const CommandQueue& queue;
    const std::vector<Program>& programs;
    std::int32_t fill_limit;
    std::int64_t day_time;
    std::size_t step_limit, visits{};
    std::optional<std::size_t> fork_limit{};
    CommandReport report{};
    std::vector<std::variant<Box, SetDayTime, SetWeather, std::vector<SetBlock>, ScoreMutation>> changes{};
    std::optional<bool> current{};
    bool checked_scores{};
    std::optional<Scoreboard> preview{};
    std::size_t inspected{}, score_writes{};

    ScoreSource selection(const Frame& frame, std::string_view text = {}) {
        auto context = source.sender;
        context.scores = nullptr;
        if (source.scores && text.contains("scores={")) {
            const auto board = read_board();
            if (board) context.scores = *board;
        }
        // Only the actor changes under 'as'. Neither form takes the
        // selected player's authority. An integer frame alone is not an
        // exact selector origin.
        if (frame.actor) context.player = frame.actor->name;
        if (frame.at) {
            context.origin = frame.at->position;
            context.allow_position = true;
        } else if (frame.positioned || frame.uncertain) context.allow_position = false;
        else if (frame.actor && !context.origin && context.allow_position) {
            const auto caller = std::ranges::find(context.online, source.sender.player, &CommandPlayer::name);
            if (caller == context.online.end() || !caller->positioned) context.allow_position = false;
            else context.origin = caller->position;
        }
        return context;
    }

    std::expected<const CommandPlayer*, std::string_view> target(const Frame& frame, std::string_view token,
                                                                 bool existence) {
        if (!source.sender.allowed || source.level != DimensionId::overworld)
            return std::unexpected("An authorized overworld player is required.");
        const auto context = selection(frame, token);
        return execution_player(token, context.player, context.online, existence, context.allow_position,
                                context.origin, context.scores);
    }

    using Reply = CommandReport::Reply;

    std::expected<const Scoreboard*, std::string> read_board() {
        if (!checked_scores) {
            if (source.pending_scores || !queue.all_pending([](auto, const CommandBody& body, auto) {
                    return !std::holds_alternative<ScoreMutation>(body);
                }))
                return std::unexpected("Score writes are pending. Retry after publication.");
            checked_scores = true;
        }
        // Pure reads never copy the board. A guard following a write
        // in this call observes the same arithmetic as the engine.
        // Failed operations can create scores with the value zero.
        if (report.last_score) {
            if (!preview) preview.emplace(*source.scores);
            while (inspected < changes.size()) {
                if (const auto* change = std::get_if<ScoreMutation>(&changes[inspected]))
                    (void)preview->apply(*change);
                ++inspected;
            }
        }
        return preview ? &*preview : source.scores;
    }

    std::expected<bool, std::string> test(const Condition& guard, const Frame& frame) {
        if (const auto* level = std::get_if<DimensionId>(&guard.target)) return (*level == source.level) != guard.unless;
        if (const auto* player = std::get_if<EntityTest>(&guard.target)) {
            const auto result = target(frame, player->token, true);
            if (!result) return std::unexpected(std::string(result.error()));
            return (*result != nullptr) != guard.unless;
        }
        if (const auto* score = std::get_if<ScoreCondition>(&guard.target)) {
            if (!source.scores || !source.sender.allowed) return std::unexpected("Scoreboard access is disabled.");
            const auto board = read_board();
            if (!board) return std::unexpected(board.error());
            auto sender = selection(frame);
            sender.scores = *board;
            const auto result = score->evaluate(**board, sender);
            if (!result) return std::unexpected(result.error());
            return *result != guard.unless;
        }
        if (!current) current = readable(source, queue);
        if (!*current || report.writes)
            return std::unexpected("Block changes may be pending. Retry after a complete tick.");
        if (frame.uncertain & guard.pos.relative_axes()) return std::unexpected("Wait for the player's accepted position.");
        auto at = frame.origin;
        if (!guard.pos.resolve(at, source.bundle.shape(source.level))) return std::unexpected("Invalid block test position.");
        const auto actual = source.engine.block(source.level, at);
        // 'loaded' asks whether this published column can be read. No
        // other failure is evidence for 'unless loaded'.
        if (std::holds_alternative<std::monostate>(guard.target)) {
            if (!actual && actual.error() == ErrorCode::unloaded_chunk) return guard.unless;
            if (!actual || *actual == gameplay::BlockState::unloaded_sentinel())
                return std::unexpected("Cannot determine whether this position is loaded.");
            return !guard.unless;
        }
        if (!actual || *actual == gameplay::BlockState::unloaded_sentinel())
            return std::unexpected("Block test requires a loaded position.");
        const auto hit = matches(source, *actual, std::get<evidence::StateSpec>(guard.target));
        if (!hit) return std::unexpected("Block test requires a known state.");
        return *hit != guard.unless;
    }

    std::expected<void, std::string> place(const TemplatePlacement& op, Frame frame) {
        const auto count = op.model->cell_count();
        if (count > max_writes - report.writes || std::cmp_greater(count, fill_limit))
            return std::unexpected("Template block limit exceeded.");
        if (frame.uncertain & op.origin.relative_axes()) return std::unexpected("Wait for the player's accepted position.");
        const auto level = source.level;
        auto at = frame.origin;
        if (!op.origin.resolve(at, source.bundle.shape(level))) return std::unexpected("Invalid template origin.");
        const auto far = op.model->far_corner(source.bundle, level, at, op.turn, op.mirror);
        if (!far) return std::unexpected("Template crosses the world boundary.");
        if (!current) current = readable(source, queue);
        if (!*current) return std::unexpected("Block changes may be pending. Retry after a complete tick.");
        // Earlier writes in this plan cannot change column availability.
        // Check the whole transformed extent, even a sparse or void edge.
        const auto first = chunk_of(at), last = chunk_of(*far);
        for (auto z = std::min(first.z, last.z); z <= std::max(first.z, last.z); ++z) {
            for (auto x = std::min(first.x, last.x); x <= std::max(first.x, last.x); ++x) {
                const BlockPos sample{std::max(x * 16, std::min(at.x, far->x)), at.y,
                                      std::max(z * 16, std::min(at.z, far->z))};
                const auto block = source.engine.block(level, sample);
                if (!block || *block == gameplay::BlockState::unloaded_sentinel())
                    return std::unexpected("Template requires all covered columns to be loaded.");
            }
        }
        auto writes = op.model->place(source.bundle, level, at, op.turn, op.mirror);
        if (!writes) return std::unexpected(writes.error());
        changes.emplace_back(std::move(*writes));
        report.writes += count;
        report.admissions += count;
        return {};
    }

    std::expected<void, std::string> bind(Frame& frame, const CommandPlayer& player, bool at) const {
        if (!at) {
            frame.actor = &player;
            return {};
        }
        const auto pos = player.position;
        const auto& shape = source.bundle.shape(source.level);
        if (!player.positioned || !within_border(pos) || pos.y < shape.min_y || pos.y >= shape.min_y + shape.height)
            return std::unexpected("A settled target within the world is required.");
        frame.at = &player;
        frame.origin = block_of(pos);
        frame.uncertain = 0;
        frame.positioned = false;
        return {};
    }

    std::expected<void, std::string> expand(const ExecutionPlayer& fork, const Frame& frame,
                                            std::vector<Frame>& next) {
        if (!source.sender.allowed || source.level != DimensionId::overworld)
            return std::unexpected("An authorized overworld player is required.");
        auto context = selection(frame, fork.token);
        const auto actor = std::ranges::find(context.online, context.player, &CommandPlayer::name);
        if (context.player.empty() || actor == context.online.end())
            return std::unexpected("Execution requires an online player.");
        if (!context.origin) {
            context.allow_position &= actor->positioned;
            context.origin = actor->position;
        }
        const auto players = match_player_selector(fork.token, actor->key, context.online, true,
                                                   context.allow_position, context.origin, context.scores);
        if (!players) return std::unexpected(std::string(players.error()));
        if (players->empty()) {
            ++report.skipped;
            return {};
        }
        if (!fork_limit) {
            const auto limit = gameplay::game_rule_value(source.bundle, source.rules, "maxCommandForkCount");
            fork_limit = std::clamp(limit, 0, static_cast<std::int32_t>(max_steps));
        }
        if (players->size() > *fork_limit - next.size())
            return std::unexpected("Command fork limit exceeded.");
        for (const auto* player : *players) {
            next.push_back(frame);
            if (auto ok = bind(next.back(), *player, fork.at); !ok) return ok;
        }
        return {};
    }

    std::expected<bool, std::string> modify(const Modifier& modifier, Frame& frame) {
        if (const auto* player = std::get_if<ExecutionPlayer>(&modifier)) {
            const auto result = target(frame, player->token, false);
            if (!result) return std::unexpected(std::string(result.error()));
            if (!*result) return false;
            if (auto ok = bind(frame, **result, player->at); !ok) return std::unexpected(std::move(ok.error()));
            return true;
        }
        if (const auto* pos = std::get_if<Position>(&modifier)) {
            frame.at = nullptr;
            frame.positioned = true;
            frame.uncertain &= pos->relative_axes();
            if (!pos->resolve(frame.origin, source.bundle.shape(source.level)))
                return std::unexpected("Invalid execution origin.");
            return true;
        }
        return test(std::get<Condition>(modifier), frame);
    }

    std::expected<void, std::string> collect(const Step& step, Frame frame, bool top) {
        // Compute a whole modifier across the current contexts before
        // planning any action. A sibling write cannot change who qualified.
        std::span<Frame> frames(&frame, 1);
        std::vector<Frame> expanded;
        const bool charged = !top || !std::holds_alternative<std::size_t>(step.action);
        if (charged && ++report.steps > step_limit) return std::unexpected("Command chain limit exceeded.");
        for (const auto& modifier : step.modifiers) {
            if (frames.size() > max_source_modifiers - visits)
                return std::unexpected("Too many command modifiers.");
            visits += frames.size();
            if (const auto* player = std::get_if<ExecutionPlayer>(&modifier); player && player->group) {
                std::vector<Frame> next;
                for (const auto& current : frames)
                    if (auto ok = expand(*player, current, next); !ok) return ok;
                if (charged && next.size() > frames.size()) {
                    report.steps += next.size() - frames.size();
                    if (report.steps > step_limit) return std::unexpected("Command chain limit exceeded.");
                }
                expanded = std::move(next);
                frames = expanded;
            } else {
                std::size_t size{};
                for (auto& current : frames) {
                    const auto match = modify(modifier, current);
                    if (!match) return std::unexpected(match.error());
                    if (*match) frames[size++] = current;
                }
                if (&modifier == &step.modifiers.back() && std::holds_alternative<std::monostate>(step.action)) {
                    if (top) report.reply = size ? Reply::passed : Reply::failed;
                    return {};
                }
                report.skipped += frames.size() - size;
                frames = frames.first(size);
            }
            if (frames.empty()) {
                if (top) report.reply = Reply::skipped;
                return {};
            }
        }
        const bool group = frames.size() > 1;
        if (top && group) report.reply = Reply::group;
        for (const auto& branch : frames)
            if (auto ok = action(step, branch, top && !group); !ok) return ok;
        return {};
    }

    std::expected<void, std::string> action(const Step& step, const Frame& frame, bool top) {
        if (const auto* call = std::get_if<std::size_t>(&step.action)) {
            if (top) report.reply = Reply::function;
            for (const auto& child : programs[*call].steps)
                if (auto status = collect(child, frame, false); !status) return status;
        } else if (const auto* placement = std::get_if<Placement>(&step.action)) {
            if (frame.uncertain & (placement->from.relative_axes() | placement->to.relative_axes()))
                return std::unexpected("Wait for the player's accepted position.");
            const auto box = placement->resolve(frame.origin, source.bundle.shape(source.level));
            if (!box || box->volume > max_writes - report.writes ||
                (placement->fill && std::cmp_greater(box->volume, fill_limit)))
                return std::unexpected("Invalid position or block limit exceeded.");
            if (top) report.reply = Reply::placement;
            changes.emplace_back(*box);
            report.writes += box->volume;
            report.admissions += box->volume;
        } else if (const auto* op = std::get_if<TemplatePlacement>(&step.action)) {
            if (top) report.reply = Reply::placement;
            return place(*op, frame);
        } else if (const auto* score = std::get_if<ScoreLine>(&step.action)) {
            if (!source.scores || !source.sender.allowed) return std::unexpected("Scoreboard access is disabled.");
            auto request = parse_score_batch(score->text, selection(frame, score->text));
            if (!request) return std::unexpected("Invalid scoreboard statement for this source.");
            if (!source.score_reply_available && (top || std::holds_alternative<ScoreWrites>(*request)))
                return std::unexpected("Too many pending scoreboard requests.");
            if (auto* query = std::get_if<ScoreQuery>(&*request)) {
                if (top) {
                    report.reply = Reply::score_read;
                    report.query = std::move(*query);
                } else {
                    const auto board = read_board();
                    if (!board) return std::unexpected(board.error());
                    report.last_read = score_query_result(**board, *query);
                    ++report.reads;
                }
                return {};
            }
            auto& group = std::get<ScoreWrites>(*request);
            const auto count = group.entries.size();
            if (count > max_score_targets - score_writes)
                return std::unexpected("Score target limit exceeded.");
            const auto first = queue.next_admission();
            if (!first || first > INT64_MAX - report.admissions - count)
                return std::unexpected("Command admission counter exhausted.");
            auto pending = std::uint64_t{queue.size()};
            if (source.pending_scores) {
                if (!source.settled || *source.settled > first) pending = UINT64_MAX;
                else pending = std::max(pending, first - *source.settled);
            }
            // The validated admission range also bounds every write in
            // this invocation. Saturate when no earlier bound is available.
            if (pending <= UINT64_MAX - score_writes) pending += score_writes;
            else pending = UINT64_MAX;
            if (!fits_score_group(*source.scores, group, pending))
                return std::unexpected("Not enough reserved scoreboard capacity.");
            if (top) {
                report.reply = Reply::score;
                report.score_receipts = count;
                report.score_sources = group.sources;
            }
            score_writes += count;
            report.admissions += count;
            report.last_score = first + report.admissions - 1;
            for (auto& write : group.entries) changes.emplace_back(std::move(write));
        } else if (const auto* calendar = std::get_if<Calendar>(&step.action)) {
            if (source.level != DimensionId::overworld) return std::unexpected("Calendar requires the overworld.");
            if (report.clocks.size() == 64) return std::unexpected("Calendar command limit exceeded.");
            const auto result = calendar->resolve(source.engine.time(), day_time);
            if (!result) return std::unexpected("Time would exceed the storage limit.");
            if (top) report.reply = Reply::calendar;
            if (const auto* time = std::get_if<SetDayTime>(&result->change)) {
                day_time = time->time;
                changes.emplace_back(*time);
            } else if (const auto* weather = std::get_if<SetWeather>(&result->change)) {
                changes.emplace_back(*weather);
            }
            std::uint64_t admission{};
            if (!std::holds_alternative<std::monostate>(result->change)) admission = queue.next_admission() + report.admissions++;
            report.clocks.push_back({admission, *result});
        }
        return {};
    }

    bool admit(CommandQueue& target) const {
        for (const auto& change : changes) {
            if (const auto* box = std::get_if<Box>(&change)) {
                if (!box->enqueue(target, has_player_rules(source.bundle.rules->id), source.level)) return false;
            } else if (const auto* writes = std::get_if<std::vector<SetBlock>>(&change)) {
                for (const auto& write : *writes)
                    if (!target.admit(write, source.level)) return false;
            } else if (const auto* write = std::get_if<ScoreMutation>(&change)) {
                // A global score always uses the overworld record key.
                if (!target.admit(*write)) return false;
            } else if (const auto* time = std::get_if<SetDayTime>(&change)) {
                if (!target.admit(*time)) return false;
            } else if (!target.admit(std::get<SetWeather>(change))) return false;
        }
        return true;
    }
};
} // namespace

std::expected<CommandReport, std::string> Functions::execute(
    std::string_view command, const CommandSource& source, CommandQueue& queue) const {
    if (command.size() > 1024) return std::unexpected("Command too long.");
    const auto words = command_words(command);
    if (words.empty() || (words.front() != "function" && words.front() != "execute" && words.front() != "place"))
        return std::unexpected("Expected function, execute or place template.");
    if (!valid_dimension(static_cast<std::uint8_t>(source.level))) return std::unexpected("Unknown execution dimension.");
    const auto& bundle = source.bundle;
    if (!bundle.rules || (index_ && (index_->rules != bundle.rules->id || index_->protocol != bundle.protocol ||
                                     index_->fingerprint != source.fingerprint)))
        return std::unexpected("Function data does not match the active world.");
    const Index empty;
    const auto& index = index_ ? *index_ : empty;
    const auto root = parse_step(command, words, bundle, index.ids, index.models);
    if (!root) return std::unexpected(std::format("Invalid command ({}).", root.error()));
    std::size_t work = 1;
    if (const auto* call = std::get_if<std::size_t>(&root->action)) {
        const auto& program = index.programs[*call];
        if (!program.error.empty()) return std::unexpected(std::format("Function {} disabled ({}).", words.back(), program.error));
        work = program.work;
    }
    const auto chain = gameplay::game_rule_value(bundle, source.rules, "maxCommandChainLength");
    if (std::cmp_greater(work, chain)) return std::unexpected("Command chain limit exceeded.");
    const auto limit = gameplay::game_rule_value(bundle, source.rules, "commandModificationBlockLimit");
    Plan plan{source, queue, index.programs, limit, source.day_time,
              std::min(max_steps, static_cast<std::size_t>(chain))};
    if (auto ok = plan.collect(*root, {source.origin, source.moving ? 7u : 0u}, true); !ok)
        return std::unexpected(std::move(ok.error()));
    auto& report = plan.report;
    if (report.reply == CommandReport::Reply::function) report.function = words.back();
    // Pure score lookups do not consume queue or replay sequence space.
    if (!report.admissions && (report.query || report.reads)) return std::move(report);
    if (queue.next_admission() > INT64_MAX - report.admissions) return std::unexpected("Command admission counter exhausted.");
    if (!queue.can_admit(report.admissions)) return std::unexpected("Command does not fit the queue.");
    if (report.admissions > 1) {
        auto staged = queue;
        if (!plan.admit(staged)) return std::unexpected("Command does not fit the queue.");
        queue = std::move(staged);
    } else if (report.admissions && !plan.admit(queue)) {
        return std::unexpected("Command does not fit the queue.");
    }
    return std::move(report);
}

} // namespace circuit::server
