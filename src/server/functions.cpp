// SPDX-License-Identifier: AGPL-3.0-only
#include "functions.hpp"
#include "container_command.hpp"
#include "command_geometry.hpp"
#include "item_predicate.hpp"
#include "structure_template.hpp"
#include <circuit/data/packs.hpp>
#include <circuit/evidence/content.hpp>
#include <circuit/evidence/trace_format.hpp>
#include <circuit/gameplay/world_types.hpp>
#include <circuit/protocol/codec.hpp>
#include <circuit/protocol/content.hpp>
#include <circuit/runtime/engine.hpp>
#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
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

bool local_axes(std::span<const std::string_view> args, const VersionBundle& bundle, Vec3& offset);

struct Position {
    Axis x, y, z;
    std::optional<Vec3> local{};

    bool parse(std::span<const std::string_view> args, const VersionBundle& bundle) {
        if (args.front().starts_with('^')) {
            if (!bundle.rules || bundle.rules->id != portal_rules) return false;
            return local_axes(args, bundle, local.emplace());
        }
        return x.parse(args[0]) && y.parse(args[1]) && z.parse(args[2]) &&
               (y.relative || bundle.world.contains_y(y.value)) &&
               within_border(BlockPos{x.relative ? 0 : x.value, 0, z.relative ? 0 : z.value});
    }

    unsigned relative_axes() const {
        if (local) return 7;
        return (x.relative ? 1u : 0u) | (y.relative ? 2u : 0u) | (z.relative ? 4u : 0u);
    }

    bool resolve(BlockPos& at, const WorldShape& shape) const {
        return !local && x.resolve(at.x) && y.resolve(at.y) && z.resolve(at.z) && within_border(at) && shape.contains_y(at.y);
    }
};

struct Box {
    BlockPos low, high;
    std::uint32_t state;
    std::size_t volume;
    std::optional<PassiveSpawner> spawner{};

    bool enqueue(CommandQueue& queue, bool placement, DimensionId level) const {
        const auto first = queue.next_admission();
        for (auto y = low.y; y <= high.y; ++y) {
            for (auto z = low.z; z <= high.z; ++z) {
                for (auto x = low.x; x <= high.x; ++x) {
                    if (!queue.admit(SetBlock{{x, y, z}, state, {}, placement, spawner}, level)) {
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
    std::optional<PassiveSpawner> spawner{};

    std::optional<Box> resolve(BlockPos origin, const WorldShape& shape) const {
        auto a = origin, b = origin;
        if (!from.resolve(a, shape) || !to.resolve(b, shape)) return {};
        return box(a, b);
    }

    std::optional<Box> box(BlockPos a, BlockPos b) const {
        const BlockPos low{std::min(a.x, b.x), std::min(a.y, b.y), std::min(a.z, b.z)};
        const BlockPos high{std::max(a.x, b.x), std::max(a.y, b.y), std::max(a.z, b.z)};
        const auto volume = std::int64_t{high.x - low.x + 1} * (high.z - low.z + 1) * (high.y - low.y + 1);
        if (volume > static_cast<std::int64_t>(max_writes)) return {};
        return Box{low, high, state, static_cast<std::size_t>(volume), spawner};
    }
};

// The command subset describes one unmodified species. Require the full
// shape rather than silently discarding nested data or inferring defaults.
std::optional<PassiveSpawner> passive_spawner(std::string_view input) {
    if (!input.starts_with('{') || !input.ends_with('}')) return {};
    input.remove_prefix(1);
    input.remove_suffix(1);
    using Member = std::int16_t PassiveSpawner::*;
    static constexpr std::pair<std::string_view, Member> fields[]{
        {"Delay", &PassiveSpawner::delay}, {"MinSpawnDelay", &PassiveSpawner::min_delay},
        {"MaxSpawnDelay", &PassiveSpawner::max_delay}, {"SpawnCount", &PassiveSpawner::count},
        {"MaxNearbyEntities", &PassiveSpawner::nearby}, {"RequiredPlayerRange", &PassiveSpawner::activation_range},
        {"SpawnRange", &PassiveSpawner::spawn_range},
    };
    PassiveSpawner result;
    bool entity{};
    std::array<bool, std::size(fields)> seen{};
    while (!input.empty()) {
        const auto separator = input.find(',');
        auto field = input.substr(0, separator);
        const auto colon = field.find(':');
        if (colon == field.npos) return {};
        const auto key = field.substr(0, colon);
        auto value = field.substr(colon + 1);
        if (key == "SpawnData") {
            constexpr std::string_view start = "{entity:{id:\"minecraft:";
            if (entity || !value.starts_with(start) || !value.ends_with("\"}}")) return {};
            value.remove_prefix(start.size());
            value.remove_suffix(3);
            if (value == "cow") result.species = AnimalSpecies::cow;
            else if (value == "pig") result.species = AnimalSpecies::pig;
            else if (value == "sheep") result.species = AnimalSpecies::sheep;
            else if (value == "chicken") result.species = AnimalSpecies::chicken;
            else return {};
            entity = true;
        } else {
            const auto* it = std::ranges::find(fields, key, [](const auto& pair) { return pair.first; });
            if (it == std::end(fields) || std::exchange(seen[it - fields], true)) return {};
            if (!value.ends_with('s') && !value.ends_with('S')) return {};
            value.remove_suffix(1);
            const auto digits = value.substr(value.starts_with('-') ? 1 : 0);
            if (digits.size() > 1 && digits.front() == '0') return {};
            const auto [end, ec] = std::from_chars(value.data(), value.data() + value.size(), result.*(it->second));
            if (ec != std::errc{} || end != value.data() + value.size()) return {};
        }
        if (separator == input.npos) break;
        input.remove_prefix(separator + 1);
        if (input.empty()) return {};
    }
    if (!entity || std::ranges::find(seen, false) != seen.end() || !result.valid()) return {};
    return result;
}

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
        // Local coordinates depend on the chosen orientation. Validate
        // the final extent after transforming both corners in that frame.
        if (!a.local && !b.local &&
            std::cmp_greater(span(a.x, b.x) * span(a.y, b.y) * span(a.z, b.z), max_writes)) return {};
    } else {
        result.to = result.from;
    }

    const auto* mapping = evidence::ContentMapping::for_game_version(bundle.schema.content_release);
    const auto* tables = protocol::ContentTables::for_protocol(bundle.protocol);
    if (!mapping || !tables) return {};
    const bool placement = bundle.rules && has_player_rules(bundle.rules->id);
    auto token = args.back();
    if (const auto brace = token.find('{'); brace != token.npos) {
        if (result.fill || !bundle.rules || bundle.rules->id != portal_rules) return {};
        const auto id = token.substr(0, brace);
        if (id != "spawner" && id != "minecraft:spawner") return {};
        result.spawner = passive_spawner(token.substr(brace));
        if (!result.spawner) return {};
        token = id;
    }
    auto name = std::string(token);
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

struct InventoryTest {
    std::string token; // Empty for a block source, which uses Condition::pos.
    ItemSlots range;
    ItemPredicate predicate;
};

struct EntityTest {
    std::string token;
};

struct ExecutionPlayer {
    enum class Mode { as, at, positioned, rotated, facing };
    std::string token;
    Mode mode;
    bool group;
    bool eyes;
};

struct Align {
    unsigned axes{};

    bool parse(std::string_view token) {
        for (char c : token) {
            const unsigned bit = c == 'x' ? 1 : c == 'y' ? 2 : c == 'z' ? 4 : 0;
            if (!bit || (axes & bit)) return false;
            axes |= bit;
        }
        return axes != 0;
    }
};

// A positioned origin keeps its fractions across calls and dimension
// changes. Block arguments share its local-axis grammar only.
struct Origin {
    Vec3 value{};
    unsigned relative{};
    bool local{};

    bool parse(std::span<const std::string_view> args, const VersionBundle& bundle) {
        local = args.front().starts_with('^');
        const auto axis = [&](std::string_view token, double& out, unsigned bit) {
            if (token.starts_with('^') != local) return false;
            if (local || token.starts_with('~')) {
                relative |= bit;
                token.remove_prefix(1);
                if (token.empty()) return true;
            }
            if (token.empty() || token.find_first_not_of("-.0123456789") != token.npos) return false;
            const auto end = token.data() + token.size();
            const auto [stop, ec] = std::from_chars(token.data(), end, out, std::chars_format::fixed);
            if (ec != std::errc{} || stop != end || !std::isfinite(out)) return false;
            if (relative & bit) return std::abs(out) < 2 * world_border;
            if (bit == 2) return bundle.world.contains_position_y(out);
            if (!token.contains('.')) out += .5;
            return out >= -world_border && out < world_border;
        };
        return axis(args[0], value.x, 1) && axis(args[1], value.y, 2) && axis(args[2], value.z, 4);
    }

    Vec3 resolve(Vec3 from) const {
        return {value.x + (relative & 1 ? from.x : 0.), value.y + (relative & 2 ? from.y : 0.),
                value.z + (relative & 4 ? from.z : 0.)};
    }
};

bool local_axes(std::span<const std::string_view> args, const VersionBundle& bundle, Vec3& offset) {
    Origin parsed;
    if (!parsed.parse(args, bundle) || !parsed.local) return false;
    offset = parsed.value;
    return true;
}

struct Facing {
    Origin point;
};

struct Anchor {
    bool eyes{};
};

bool anchor(std::string_view word, bool& eyes) {
    eyes = word == "eyes";
    return eyes || word == "feet";
}

using Angles = std::pair<float, float>;
struct Rotation {
    Angles angles{};
    bool relative_yaw{}, relative_pitch{};

    bool parse(std::string_view yaw, std::string_view pitch) {
        const auto axis = [](std::string_view token, float& out, bool& relative) {
            relative = token.starts_with('~');
            if (relative) {
                token.remove_prefix(1);
                if (token.empty()) return true;
            }
            if (token.empty() || token.find_first_not_of("-.0123456789") != token.npos) return false;
            const auto end = token.data() + token.size();
            const auto [stop, ec] = std::from_chars(token.data(), end, out, std::chars_format::fixed);
            return ec == std::errc{} && stop == end && std::isfinite(out);
        };
        return axis(yaw, angles.first, relative_yaw) && axis(pitch, angles.second, relative_pitch);
    }
};

struct Condition {
    Position pos;
    // A loaded-position check, block, dimension, score, inventory or online player test.
    std::variant<std::monostate, evidence::StateSpec, DimensionId, ScoreCondition, EntityTest, InventoryTest> target;
    bool unless{};
};

using Ids = std::map<std::string, std::size_t>;
struct ScoreLine {
    std::string text;
};

using Modifier = std::variant<Position, Origin, Facing, Rotation, Anchor, Align, Condition, ExecutionPlayer, DimensionId>;
struct Step {
    std::vector<Modifier> modifiers;
    // A terminal test, placement, function call, calendar command or score statement.
    std::variant<std::monostate, Placement, std::size_t, Calendar, TemplatePlacement, ScoreLine> action;
};

std::expected<Step, std::string_view> parse_step(std::string_view text, std::span<const std::string_view> args,
                                                const VersionBundle& bundle, const Ids& ids, const Templates& models,
                                                const data::DataPacks* packs,
                                                const protocol::ComponentContext* context,
                                                CommandSource::ItemError* error = nullptr) {
    Step step;
    if (args.empty()) return std::unexpected("empty command");
    if (args.front() == "execute") {
        args = args.subspan(1);
        while (!args.empty() && args.front() != "run") {
            if (step.modifiers.size() == max_modifiers) return std::unexpected("too many execute modifiers");
            const bool current = bundle.rules && bundle.rules->id == portal_rules;
            using Mode = ExecutionPlayer::Mode;
            const auto selected = [&]() -> std::optional<Mode> {
                if (args.front() == "as") return Mode::as;
                if (args.front() == "at") return Mode::at;
                if (args.size() < 2) return {};
                if (args.front() == "positioned" && args[1] == "as") return Mode::positioned;
                if (args.front() == "rotated" && args[1] == "as") return Mode::rotated;
                if (args.front() == "facing" && args[1] == "entity") return Mode::facing;
                return {};
            }();
            if (selected) {
                if (*selected != Mode::as && *selected != Mode::at) args = args.subspan(1);
                if (!current || args.size() < 2 || !valid_execution_target(args[1], true))
                    return std::unexpected("expected an execution player under v15");
                const bool group = !valid_execution_target(args[1], false);
                const auto token = args[1];
                args = args.subspan(2);
                bool eyes{};
                if (*selected == Mode::facing) {
                    if (args.empty() || !anchor(args.front(), eyes))
                        return std::unexpected("expected target anchor eyes or feet");
                    args = args.subspan(1);
                }
                step.modifiers.emplace_back(ExecutionPlayer{std::string(token), *selected, group, eyes});
                continue;
            }
            if (args.front() == "anchored") {
                Anchor at;
                if (!current || args.size() < 2 || !anchor(args[1], at.eyes))
                    return std::unexpected("expected eyes or feet under v15");
                step.modifiers.emplace_back(at);
                args = args.subspan(2);
                continue;
            }
            if (args.front() == "rotated") {
                Rotation turn;
                if (!current || args.size() < 3 || !turn.parse(args[1], args[2]))
                    return std::unexpected("expected yaw and pitch under v15");
                step.modifiers.emplace_back(turn);
                args = args.subspan(3);
                continue;
            }
            if (args.front() == "facing") {
                Facing look;
                if (!current || args.size() < 4 || !look.point.parse(args.subspan(1, 3), bundle))
                    return std::unexpected("expected a facing position under v15");
                step.modifiers.emplace_back(look);
                args = args.subspan(4);
                continue;
            }
            if (args.front() == "align") {
                Align alignment;
                if (!current || args.size() < 2 || !alignment.parse(args[1]))
                    return std::unexpected("expected distinct alignment axes under v15");
                step.modifiers.emplace_back(alignment);
                args = args.subspan(2);
                continue;
            }
            if (args.front() == "in") {
                if (!current || args.size() < 2)
                    return std::unexpected("expected a dimension under v15");
                auto name = std::string(args[1]);
                if (!name.contains(':')) name.insert(0, "minecraft:");
                const auto level = dimension_by_name(name);
                if (!level) return std::unexpected("unknown dimension");
                step.modifiers.emplace_back(*level);
                args = args.subspan(2);
                continue;
            }
            if (args.front() == "positioned") {
                if (args.size() < 4) return std::unexpected("expected positioned coordinates");
                const auto coords = args.subspan(1, 3);
                if (current) {
                    Origin origin;
                    if (!origin.parse(coords, bundle)) return std::unexpected("invalid positioned coordinates");
                    step.modifiers.emplace_back(origin);
                } else {
                    Position origin;
                    if (!origin.parse(coords, bundle)) return std::unexpected("invalid positioned coordinates");
                    step.modifiers.emplace_back(origin);
                }
                args = args.subspan(4);
                continue;
            }
            if (args.size() < 3 || (args.front() != "if" && args.front() != "unless"))
                return std::unexpected("expected as, at, in, positioned, align, rotated, anchored, facing, if, unless or run");
            Condition condition;
            condition.unless = args.front() == "unless";
            if (args[1] == "items") {
                const bool block = args[2] == "block";
                const auto length = block ? 8u : 6u;
                if (!current || args.size() < length) return std::unexpected("expected an inventory test under v15");
                if (block) {
                    if (!condition.pos.parse(args.subspan(3, 3), bundle))
                        return std::unexpected("invalid inventory position");
                } else if (args[2] != "entity" || !valid_execution_target(args[3], true)) {
                    return std::unexpected("expected a player inventory or a block position");
                }
                const auto slot = args[length - 2], predicate = args[length - 1];
                const auto range = parse_item_slots(slot, bundle.protocol == 772);
                if (!range) {
                    if (error) *error = {"slot.unknown", slot.data() - text.data() + slot.size(), std::string(slot)};
                    return std::unexpected("unknown item slot or range");
                }
                const auto* tables = protocol::ContentTables::for_protocol(bundle.protocol);
                if (!tables) return std::unexpected("unknown item registry");
                const auto start = predicate.data() - text.data();
                std::size_t consumed{};
                auto item = parse_item_filter(text.substr(start), *tables, context, consumed);
                if (!item) {
                    const auto& reason = item.error();
                    if (error) *error = {reason.key, predicate.data() - text.data() + reason.offset, reason.name};
                    return std::unexpected("invalid item predicate");
                }
                if (!item->bind(packs, context)) {
                    if (error) *error = {"arguments.item.tag.unknown", start + consumed, item->tag};
                    return std::unexpected("unknown item tag");
                }
                condition.target = InventoryTest{block ? std::string{} : std::string(args[3]), *range, std::move(*item)};
                args = args.subspan(length);
                while (!args.empty() && args[0].data() < predicate.data() + consumed) args = args.subspan(1);
            } else if (args[1] == "entity") {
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
    if (!op || (op->spawner && level != DimensionId::overworld)) return false;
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

Functions Functions::compile(const VersionBundle& bundle, const data::DataPacks& packs,
                             const protocol::ComponentContext* components) {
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
            auto step = parse_step(text, words, bundle, index->ids, index->models, &packs, components);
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
            !std::holds_alternative<SetDifficulty>(body) && !std::holds_alternative<CommandStorage>(body)) return false;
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

// Read exactly the addressed block. A paired chest is two separate
// inventories here. Never project a combined menu or decode opaque NBT.
std::expected<std::vector<ItemStack>, CommandSource::ItemError>
container(const runtime::Engine& engine, DimensionId dimension, BlockPos pos, bool destination = false) {
    using Error = CommandSource::ItemError;
    const auto state = engine.block(dimension, pos);
    if (!state) {
        if (state.error() == ErrorCode::unloaded_chunk) return std::unexpected(Error{"argument.pos.unloaded"});
        return std::unexpected(Error{});
    }
    const auto size = gameplay::container_size(state->type());
    if (!size) return std::unexpected(Error{destination ? "commands.item.target.not_a_container" :
                                                       "commands.item.source.not_a_container", {}, {}, false, pos});
    if (destination && !state->is(gameplay::BlockType::chest) && !state->is(gameplay::BlockType::barrel))
        return std::unexpected(Error{});
    auto entry = engine.block_entity(dimension, pos);
    if (!entry || !*entry || (*entry)->kind != state->type() || (*entry)->slots.size() != size)
        return std::unexpected(Error{});
    return std::move((*entry)->slots);
}

struct Frame {
    BlockPos origin;
    unsigned uncertain{};
    bool positioned{};
    const CommandPlayer* actor{};
    DimensionId level{DimensionId::overworld};
    std::optional<Vec3> exact{};
    std::optional<Angles> rotation{};
    bool eyes{};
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
    // Each branch carries its destination through preflight, even if
    // another branch writes the same coordinates in a different world.
    using Region = std::pair<DimensionId, Box>;
    using Template = std::pair<DimensionId, std::vector<SetBlock>>;
    std::vector<std::variant<Region, SetDayTime, SetWeather, Template, ScoreMutation>> changes{};
    std::optional<bool> current{};
    bool checked_scores{};
    std::optional<Scoreboard> preview{};
    std::size_t inspected{}, score_writes{}, inventory_work{};
    int last_count{};
    CommandSource::ItemError inventory_error{};

    bool authorized_actor() const {
        return source.sender.allowed && caller();
    }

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
        context.dimension = frame.level;
        if (frame.exact && !frame.uncertain) {
            context.origin = *frame.exact;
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
        if (!authorized_actor()) return std::unexpected("An authorized player in the source dimension is required.");
        const auto context = selection(frame, token);
        return execution_player(token, context.player, context.online, existence, context.allow_position,
                                context.origin, context.scores, frame.level);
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

    std::expected<int, std::string> count_items(const InventoryTest& test, const Position& pos, const Frame& frame) {
        if (!source.inspect || !authorized_actor())
            return std::unexpected("An authorized player inventory source is required.");
        if (!test.predicate.tag.empty() && (!source.packs || source.packs->fingerprint() != source.fingerprint))
            return std::unexpected("Item tags do not match the active world.");
        const auto matcher = test.predicate.bind(source.packs, source.components);
        if (!matcher) return std::unexpected("Item tag or component registry unavailable.");
        if (test.token.empty()) {
            if (!current) current = readable(source, queue);
            if (!*current || report.writes)
                return std::unexpected("Block changes may be pending. Retry after a complete tick.");
            // Bound copies as well as comparisons, including a single slot
            // read repeated by a fork. The largest supported block has 27 slots.
            constexpr auto work = gameplay::container_size(gameplay::BlockType::chest);
            if (work > max_source_modifiers - inventory_work)
                return std::unexpected("Too many inventory checks.");
            inventory_work += work;
            auto at = frame.origin;
            if ((frame.uncertain & pos.relative_axes()) || !resolve(pos, frame, at))
                return std::unexpected("Inventory position is unavailable.");
            const auto stacks = container(source.engine, frame.level, at);
            if (!stacks) {
                inventory_error = stacks.error();
                return std::unexpected("Block inventory is unavailable.");
            }
            int total{};
            for (int i = test.range.first; i <= test.range.last && std::cmp_less(i, stacks->size()); ++i) {
                const auto& stack = (*stacks)[i];
                if (matcher->matches(stack)) total += stack.count;
            }
            return total;
        }
        // A fork can repeatedly select the whole roster. Bound both the
        // selector scans and the slots inspected across this invocation.
        if (source.sender.online.size() > max_source_modifiers - inventory_work)
            return std::unexpected("Too many inventory checks.");
        inventory_work += source.sender.online.size();
        int total{};
        const auto inspect = [&](const CommandPlayer& player) -> std::expected<void, std::string> {
            const auto width = static_cast<std::size_t>(test.range.last - test.range.first + 1);
            // The session checks outstanding commands for a possible
            // change to this player's published inventory.
            if (width > max_source_modifiers - inventory_work ||
                queue.size() > max_source_modifiers - inventory_work - width)
                return std::unexpected("Too many inventory checks.");
            inventory_work += width + queue.size();
            const auto value = source.inspect(player.key, test.range, *matcher);
            if (!value || *value < 0 || *value > INT32_MAX - total)
                return std::unexpected("Player inventory is unavailable.");
            total += *value;
            return {};
        };
        // No target is an execution error, even under unless. A genuine
        // empty inventory still participates and contributes zero.
        const auto missing = [&] {
            inventory_error.key = "argument.entity.notfound.entity";
            return std::unexpected(std::string("No inventory target."));
        };
        if (!test.token.starts_with('@')) {
            const auto* player = command_player_named(test.token, source.sender.online);
            if (!player) return missing();
            if (auto ok = inspect(*player); !ok) return std::unexpected(std::move(ok.error()));
        } else {
            const auto players = selection_group(frame, test.token, SelectorReadiness::settled);
            if (!players) return std::unexpected(std::string(players.error()));
            if (players->empty()) return missing();
            for (const auto* player : *players)
                if (auto ok = inspect(*player); !ok) return std::unexpected(std::move(ok.error()));
        }
        return total;
    }

    std::expected<bool, std::string> test(const Condition& guard, const Frame& frame) {
        if (const auto* items = std::get_if<InventoryTest>(&guard.target)) {
            auto count = count_items(*items, guard.pos, frame);
            if (!count) return std::unexpected(std::move(count.error()));
            last_count = *count;
            return (*count != 0) != guard.unless;
        }
        if (const auto* level = std::get_if<DimensionId>(&guard.target)) return (*level == frame.level) != guard.unless;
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
        if (!resolve(guard.pos, frame, at)) return std::unexpected("Invalid block test position.");
        const auto actual = source.engine.block(frame.level, at);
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
        const auto level = frame.level;
        auto at = frame.origin;
        if (!resolve(op.origin, frame, at)) return std::unexpected("Invalid template origin.");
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
        changes.emplace_back(Template{frame.level, std::move(*writes)});
        report.writes += count;
        report.admissions += count;
        return {};
    }

    const CommandPlayer* caller() const {
        const auto& players = source.sender.online;
        const auto it = std::ranges::find(players, source.sender.player, &CommandPlayer::name);
        return it != players.end() && it->dimension == source.level ? &*it : nullptr;
    }

    Frame initial_frame() const {
        return {.origin = source.origin, .uncertain = source.moving ? 7u : 0u, .level = source.level,
                .rotation = source.moving ? std::nullopt : orientation(caller())};
    }

    static std::optional<Angles> orientation(const CommandPlayer* player) {
        if (!player || !player->positioned || !std::isfinite(player->yaw) || !std::isfinite(player->pitch)) return {};
        return Angles{player->yaw, player->pitch};
    }

    static std::optional<Vec3> eyes(Vec3 point, const CommandPlayer* player) {
        if (!player || !player->positioned || !player->pose) return {};
        point.y += geometry::eye_height(*player->pose);
        return point;
    }

    std::optional<Vec3> anchor_point(const Frame& frame) const {
        if (frame.uncertain) return {};
        auto point = origin(frame);
        if (frame.eyes) return eyes(point, frame.actor ? frame.actor : caller());
        return point;
    }

    std::optional<Vec3> local_point(const Frame& frame, Vec3 offset) const {
        const auto start = anchor_point(frame);
        if (!start || !frame.rotation) return {};
        const auto [yaw, pitch] = *frame.rotation;
        return geometry::local_point(*start, offset, std::fmod(yaw, 360.f), std::fmod(pitch, 360.f));
    }

    std::optional<Vec3> point(const Frame& frame, const Origin& pos) const {
        if (pos.local) return local_point(frame, pos.value);
        return pos.resolve(origin(frame));
    }

    bool resolve(const Position& pos, const Frame& frame, BlockPos& at) const {
        const auto& shape = source.bundle.shape(frame.level);
        if (!pos.local) return pos.resolve(at, shape);
        const auto p = local_point(frame, *pos.local);
        if (!p || !within_border(*p) || !shape.contains_position_y(p->y)) return false;
        at = block_of(*p);
        return true;
    }

    std::expected<void, std::string> face(Frame& frame, Vec3 target) const {
        const auto start = anchor_point(frame);
        if (!start || !within_border(target)) return std::unexpected("A settled facing position is required.");
        frame.rotation = geometry::facing_angles(*start, target);
        return {};
    }

    std::expected<void, std::string> bind(Frame& frame, const CommandPlayer& player, ExecutionPlayer::Mode mode,
                                          bool target_eyes) const {
        if (mode == ExecutionPlayer::Mode::as) {
            frame.actor = &player;
            return {};
        }
        const auto pos = player.position;
        if (!valid_dimension(static_cast<std::uint8_t>(player.dimension)))
            return std::unexpected("Invalid target dimension.");
        if (mode == ExecutionPlayer::Mode::rotated) {
            frame.rotation = orientation(&player);
            if (!frame.rotation) return std::unexpected("Wait for a settled rotation.");
            return {};
        }
        // "positioned as" takes coordinates only. "at" changes world and rotation too.
        if (mode == ExecutionPlayer::Mode::at) {
            frame.level = player.dimension;
            frame.rotation = orientation(&player);
        }
        const auto& shape = source.bundle.shape(player.dimension);
        if (!player.positioned || !within_border(pos) || pos.y < shape.min_y || pos.y >= shape.min_y + shape.height)
            return std::unexpected("A settled target within the world is required.");
        if (mode == ExecutionPlayer::Mode::facing) {
            if (!target_eyes) return face(frame, pos);
            const auto look = eyes(pos, &player);
            if (!look) return std::unexpected("A settled target pose is required.");
            return face(frame, *look);
        }
        frame.exact = pos;
        frame.origin = block_of(pos);
        frame.uncertain = 0;
        frame.positioned = false;
        return {};
    }

    std::expected<std::vector<const CommandPlayer*>, std::string_view>
    selection_group(const Frame& frame, std::string_view token, SelectorReadiness readiness) {
        if (!authorized_actor()) return std::unexpected("An authorized player in the source dimension is required.");
        auto context = selection(frame, token);
        const auto actor = std::ranges::find(context.online, context.player, &CommandPlayer::name);
        if (context.player.empty() || actor == context.online.end())
            return std::unexpected("Execution requires an online player.");
        if (!context.origin) {
            context.allow_position &= actor->positioned;
            context.origin = actor->position;
        }
        return match_player_selector(token, actor->key, context.online, true,
                                     context.allow_position, context.origin, context.scores,
                                     readiness, frame.level);
    }

    std::expected<void, std::string> expand(const ExecutionPlayer& fork, const Frame& frame,
                                            std::vector<Frame>& next) {
        const auto players = selection_group(frame, fork.token, SelectorReadiness::current);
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
            if (auto ok = bind(next.back(), *player, fork.mode, fork.eyes); !ok) return ok;
        }
        return {};
    }

    Vec3 origin(const Frame& frame) const {
        if (frame.exact) return *frame.exact;
        if (!frame.positioned && !frame.uncertain) {
            if (const auto* user = caller(); user && user->positioned && within_border(user->position) &&
                std::abs(user->position.y) <= 4096 && block_of(user->position) == frame.origin) return user->position;
        }
        return {double(frame.origin.x), double(frame.origin.y), double(frame.origin.z)};
    }

    std::expected<bool, std::string> modify(const Modifier& modifier, Frame& frame) {
        if (const auto* player = std::get_if<ExecutionPlayer>(&modifier)) {
            const auto result = target(frame, player->token, false);
            if (!result) return std::unexpected(std::string(result.error()));
            if (!*result) return false;
            if (auto ok = bind(frame, **result, player->mode, player->eyes); !ok) return std::unexpected(std::move(ok.error()));
            return true;
        }
        if (const auto* to = std::get_if<DimensionId>(&modifier)) {
            if (frame.level == *to) return true;
            // Scale the actual source coordinates before flooring. For
            // example, -0.5 in the Nether corresponds to -4, not -8.
            const auto scale = frame.level == DimensionId::the_nether ? 8. :
                               *to == DimensionId::the_nether ? .125 : 1.;
            auto p = origin(frame);
            p.x *= scale;
            p.z *= scale;
            if (!within_border(p)) return std::unexpected("Execution origin outside the world.");
            frame.origin = block_of(p);
            frame.exact = p;
            frame.level = *to;
            return true;
        }
        if (const auto* anchor = std::get_if<Anchor>(&modifier)) {
            frame.eyes = anchor->eyes;
            return true;
        }
        if (const auto* turn = std::get_if<Rotation>(&modifier)) {
            if ((turn->relative_yaw || turn->relative_pitch) && !frame.rotation)
                return std::unexpected("Wait for a settled rotation.");
            auto [yaw, pitch] = turn->angles;
            if (turn->relative_yaw) yaw += frame.rotation->first;
            if (turn->relative_pitch) pitch += frame.rotation->second;
            if (!std::isfinite(yaw) || !std::isfinite(pitch)) return std::unexpected("Invalid rotation.");
            frame.rotation = Angles{yaw, pitch};
            return true;
        }
        if (const auto* look = std::get_if<Facing>(&modifier)) {
            const auto target = point(frame, look->point);
            if (!target) return std::unexpected("Wait for a settled facing target.");
            if (auto ok = face(frame, *target); !ok) return std::unexpected(std::move(ok.error()));
            return true;
        }
        if (const auto* align = std::get_if<Align>(&modifier)) {
            auto p = origin(frame);
            if (align->axes & 1) p.x = std::floor(p.x);
            if (align->axes & 2) p.y = std::floor(p.y);
            if (align->axes & 4) p.z = std::floor(p.z);
            frame.exact = p;
            return true;
        }
        if (const auto* pos = std::get_if<Origin>(&modifier)) {
            const auto resolved = point(frame, *pos);
            if (!resolved) return std::unexpected("Wait for a settled local coordinate frame.");
            const auto p = *resolved;
            frame.eyes = false;
            if (!within_border(p) || !source.bundle.shape(frame.level).contains_position_y(p.y))
                return std::unexpected("Invalid execution origin.");
            frame.uncertain &= pos->relative;
            frame.origin = block_of(p);
            frame.exact = p;
            return true;
        }
        if (const auto* pos = std::get_if<Position>(&modifier)) {
            frame.exact.reset();
            frame.positioned = true;
            frame.uncertain &= pos->relative_axes();
            if (!pos->resolve(frame.origin, source.bundle.shape(frame.level)))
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
                const bool terminal = &modifier == &step.modifiers.back() &&
                                      std::holds_alternative<std::monostate>(step.action);
                const auto* guard = std::get_if<Condition>(&modifier);
                const bool inventory = top && terminal && guard && std::holds_alternative<InventoryTest>(guard->target);
                if (inventory) report.items.emplace().unless = guard->unless;
                std::size_t size{};
                for (auto& current : frames) {
                    const auto match = modify(modifier, current);
                    if (!match) {
                        if (top && !inventory_error.key.empty() && source.item_error) {
                            inventory_error.silent = !terminal;
                            *source.item_error = std::move(inventory_error);
                        }
                        return std::unexpected(match.error());
                    }
                    if (inventory && (*match || frames.size() == 1)) report.items->counts.push_back(last_count);
                    if (*match) frames[size++] = current;
                }
                if (terminal) {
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
            if (placement->spawner && frame.level != DimensionId::overworld)
                return std::unexpected("Configured spawners require the overworld.");
            auto a = frame.origin, b = frame.origin;
            if (!resolve(placement->from, frame, a) || !resolve(placement->to, frame, b))
                return std::unexpected("Invalid position or block limit exceeded.");
            const auto box = placement->box(a, b);
            if (!box || box->volume > max_writes - report.writes ||
                (placement->fill && std::cmp_greater(box->volume, fill_limit)))
                return std::unexpected("Invalid position or block limit exceeded.");
            if (top) report.reply = Reply::placement;
            changes.emplace_back(Region{frame.level, *box});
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
            if (const auto* box = std::get_if<Region>(&change)) {
                if (!box->second.enqueue(target, has_player_rules(source.bundle.rules->id), box->first)) return false;
            } else if (const auto* writes = std::get_if<Template>(&change)) {
                for (const auto& write : writes->second)
                    if (!target.admit(write, writes->first)) return false;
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

std::optional<BlockPos> container_position(std::span<const std::string_view> position,
                                           const CommandSource& source, const CommandQueue& queue) {
    const auto& bundle = source.bundle;
    if (!bundle.rules || bundle.rules->id != portal_rules || position.size() != 3 ||
        !valid_dimension(static_cast<std::uint8_t>(source.level)) || !readable(source, queue))
        return {};
    Position pos;
    const std::vector<Program> empty;
    const Plan reader{source, queue, empty, 0, source.day_time, 0};
    const auto frame = reader.initial_frame();
    auto at = frame.origin;
    if (!reader.authorized_actor() || !pos.parse(position, bundle) || (pos.relative_axes() & frame.uncertain) ||
        !reader.resolve(pos, frame, at)) return {};
    return at;
}

std::expected<ContainerSlot, CommandSource::ItemError>
resolve_container_slot(std::span<const std::string_view> position, int slot, const CommandSource& source,
                       const CommandQueue& queue, bool destination) {
    using Error = CommandSource::ItemError;
    const auto resolved = container_position(position, source, queue);
    if (!resolved) return std::unexpected(Error{});
    const auto at = *resolved;
    auto contents = container(source.engine, source.level, at, destination);
    if (!contents) return std::unexpected(contents.error());
    if (slot < 0 || !std::cmp_less(slot, contents->size()))
        return std::unexpected(Error{destination ? "commands.item.target.no_such_slot" :
                                                    "commands.item.source.no_such_slot"});
    return ContainerSlot{at, std::move((*contents)[slot])};
}

std::expected<CommandReport, std::string> Functions::execute(
    std::string_view command, const CommandSource& source, CommandQueue& queue) const {
    if (source.item_error) *source.item_error = {};
    if (command.size() > 1024) return std::unexpected("Command too long.");
    const auto words = command_words(command);
    if (words.empty() || (words.front() != "function" && words.front() != "execute" && words.front() != "place" &&
                          !(source.sender.allowed && geometry::local_placement(words))))
        return std::unexpected("Expected function, execute or place template.");
    if (!valid_dimension(static_cast<std::uint8_t>(source.level))) return std::unexpected("Unknown execution dimension.");
    const auto& bundle = source.bundle;
    if (!bundle.rules || (index_ && (index_->rules != bundle.rules->id || index_->protocol != bundle.protocol ||
                                     index_->fingerprint != source.fingerprint)))
        return std::unexpected("Function data does not match the active world.");
    const Index empty;
    const auto& index = index_ ? *index_ : empty;
    const auto root = parse_step(command, words, bundle, index.ids, index.models, source.packs, source.components, source.item_error);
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
    if (auto ok = plan.collect(*root, plan.initial_frame(), true); !ok)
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
