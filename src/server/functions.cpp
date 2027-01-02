// SPDX-License-Identifier: AGPL-3.0-only
#include "implicit_block_data.hpp"
#include "functions.hpp"
#include "team_command.hpp"
#include "scheduled_summon.hpp"
#include "command_data.hpp"
#include "editor_data.hpp"
#include <circuit/gameplay/work_limits.hpp>
#include <circuit/gameplay/editor_cell.hpp>
#include "../view/storage_path.hpp"
#include "../view/inventory_line.hpp"
#include "../view/command_node.hpp"
#include "../view/command_point.hpp"
#include "../view/program_effect.hpp"
#include "../view/bossbar.hpp"
#include "../view/calendar_feedback.hpp"
#include "../view/border_command.hpp"
#include "../view/attribute_query.hpp"
#include "../view/forceload.hpp"
#include "../view/operation_feedback.hpp"
#include "../view/command_error.hpp"
#include <circuit/gameplay/actor_items.hpp>
#include <circuit/gameplay/game_data.hpp>
#include "../view/data_command.hpp"
#include <circuit/gameplay/player.hpp>
#include <circuit/gameplay/experience.hpp>
#include <circuit/gameplay/living.hpp>
#include <circuit/gameplay/rng.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/gameplay/block_result.hpp>
#include <circuit/gameplay/command_cell.hpp>
#include "structure_query.hpp"
#include "function_macro.hpp"
#include "item_argument.hpp"
#include "item_text.hpp"
#include "item_modify.hpp"
#include "entity_test.hpp"
#include "reward_tables.hpp"
#include "sound_seed.hpp"
#include "block_argument.hpp"
#include "container_command.hpp"
#include "operation_line.hpp"
#include "command_geometry.hpp"
#include "item_predicate.hpp"
#include "nbt_path.hpp"
#include "snbt.hpp"
#include "storage_syntax.hpp"
#include "entity_selector.hpp"
#include "text_component.hpp"
#include "../view/data_command.hpp"
#include "../view/player_label.hpp"
#include "entity_target.hpp"
#include "registries.hpp"
#include "cart_data.hpp"
#include "trial_data.hpp"
#include "excavation_data.hpp"
#include "hive_data.hpp"
#include "heart_data.hpp"
#include "nested_argument.hpp"
#include <circuit/server/components.hpp>
#include <circuit/gameplay/trial_cell.hpp>
#include "structure_template.hpp"
#include "../gameplay/mount.hpp"
#include <circuit/contracts/text.hpp>
#include <circuit/protocol/nbt_text.hpp>
#include <circuit/gameplay/spawner.hpp>
#include <circuit/gameplay/jukebox.hpp>
#include <circuit/gameplay/decorated_pot.hpp>
#include <circuit/gameplay/bonus_chest.hpp>
#include <circuit/gameplay/reward_loot.hpp>
#include <circuit/gameplay/sequence_hash.hpp>
#include <circuit/gameplay/enchantment_names.hpp>
#include <circuit/auth/json.hpp>
#include <circuit/data/packs.hpp>
#include <circuit/evidence/content.hpp>
#include <circuit/evidence/trace_format.hpp>
#include <circuit/gameplay/entity_bounds.hpp>
#include <circuit/gameplay/block_registry.hpp>
#include <circuit/gameplay/light.hpp>
#include <circuit/gameplay/world_types.hpp>
#include <circuit/gameplay/rules.hpp>
#include <circuit/protocol/codec.hpp>
#include <circuit/protocol/content.hpp>
#include <circuit/runtime/engine.hpp>
#include <algorithm>
#include <array>
#include <bit>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <deque>
#include <format>
#include <map>
#include <optional>
#include <ranges>
#include <set>
#include <utility>
#include <variant>

namespace circuit::server {
using namespace contracts;
namespace {
using Words = std::vector<std::string_view>;

// Additional resource limits for operator-supplied command programs.
// A function may have as many lines as one chain runs. A pack may have more.
constexpr std::size_t max_steps = 4096, max_lines = 65536, max_line = 2000000, max_source_steps = 262144;
constexpr std::size_t max_writes = StoredPlacement::max_fill;
// Parse each external file at most once, including malformed resources.
// Bound the decoded index independently of the compressed pack limit.
constexpr std::size_t max_templates = 64, max_template_cells = 4 * 32768;
// A command remains one instruction. Bound its straight-line work and
// storage separately, retaining the original two-modifier source budget.
constexpr std::size_t max_modifiers = 16, max_source_modifiers = 131072, max_pack_modifiers = max_source_steps * 2;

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

    bool parse(std::span<const std::string_view> args, const VersionBundle& bundle, bool defer_height = false,
               bool defer_border = false) {
        if (args.front().starts_with('^')) {
            if (!bundle.rules || bundle.rules->id != portal_rules) return false;
            return local_axes(args, bundle, local.emplace());
        }
        return x.parse(args[0]) && y.parse(args[1]) && z.parse(args[2]) &&
               (defer_height || y.relative || bundle.world.contains_y(y.value)) &&
               (defer_border || within_border(BlockPos{x.relative ? 0 : x.value, 0, z.relative ? 0 : z.value}));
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
    CommandRecord program{};
    trial::Record device{};
    Brushable treasure{};
    apiary::Record hive{};
    HeartRecord heart{};
    cage_plan::Record plan{};
    editor::Record editor{};

    bool enqueue(CommandQueue& queue, bool placement, DimensionId level) const {
        const auto first = queue.next_admission();
        for (auto y = low.y; y <= high.y; ++y) {
            for (auto z = low.z; z <= high.z; ++z) {
                for (auto x = low.x; x <= high.x; ++x) {
                    if (!queue.admit(SetBlock{{x, y, z}, state, {}, placement, spawner, program, device, treasure, hive, heart, plan, editor}, level)) {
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
    CommandRecord program{};
    trial::Record device{};
    Brushable treasure{};
    apiary::Record hive{};
    HeartRecord heart{};
    cage_plan::Record plan{};
    editor::Record editor{};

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
        return Box{low, high, state, static_cast<std::size_t>(volume), spawner, program, device, treasure, hive, heart, plan, editor};
    }
};

// One plain species, with a complete clock if one is supplied. The
// configured cages in clicks.txt on 1.21.8 supply just SpawnData.
std::optional<PassiveSpawner> parse_spawner(std::string_view input, bool default_clock) {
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
            constexpr std::string_view start = "{entity:{id:\"";
            if (entity || value.size() < start.size() + 3 || !value.starts_with(start) || !value.ends_with("\"}}")) return {};
            value.remove_prefix(start.size());
            value.remove_suffix(3);
            if (!gameplay::set_spawner_target(result, value)) return {};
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
    if (!entity || !result.valid()) return {};
    if (std::ranges::contains(seen, false) && (!default_clock || std::ranges::contains(seen, true))) return {};
    return result;
}

// A spawner with several candidates, light rules or data of its creatures.
std::optional<PassiveSpawner> parse_spawner(const protocol::nbt::Tag& data, cage_plan::Record& plan) {
    using protocol::nbt::TagType;
    if (data.type() != TagType::compound) return {};
    PassiveSpawner result;
    for (const auto& key : data.keys()) {
        if (key == "SpawnData" || key == "SpawnPotentials") continue;
        const auto field = std::ranges::find(cart_data::timing, key, [](const auto& pair) { return pair.first; });
        const auto* value = data.find(key);
        if (field == std::end(cart_data::timing) || value->type() < TagType::byte_ || value->type() > TagType::long_ ||
            !std::in_range<std::int16_t>(value->integer())) return {};
        result.*(field->second) = static_cast<std::int16_t>(value->integer());
    }
    if (!read_spawner_plan(data, result, plan) || !plan) return {};
    gameplay::BlockEntity cell{};
    cell.kind = gameplay::BlockType::other;
    cell.spawner = result;
    cell.plan = plan;
    if (!cell.valid_spawner()) return {};
    return result;
}

bool configured_spawner(std::string_view token) {
    return token.starts_with("spawner{") || token.starts_with("minecraft:spawner{");
}

bool heart_id(std::string_view id) {
    if (id.starts_with("minecraft:")) id.remove_prefix(10);
    return id.substr(0,id.find('[')) == "creaking_heart";
}

bool hive_id(std::string_view id) {
    if (id.starts_with("minecraft:")) id.remove_prefix(10);
    id = id.substr(0, id.find('['));
    return id == "beehive" || id == "bee_nest";
}

bool excavation(std::string_view id) {
    if (id.starts_with("minecraft:")) id.remove_prefix(10);
    id = id.substr(0, id.find('['));
    return id == "suspicious_sand" || id == "suspicious_gravel";
}

bool trial_device(std::string_view id) {
    if (id.starts_with("minecraft:")) id.remove_prefix(10);
    id = id.substr(0, id.find('['));
    return id == "trial_spawner" || id == "vault";
}

bool editable(std::string_view id) {
    if (id.starts_with("minecraft:")) id.remove_prefix(10);
    id = id.substr(0, id.find('['));
    return id == "structure_block" || id == "jigsaw";
}

bool programmable(std::string_view id) {
    if (id.starts_with("minecraft:")) id.remove_prefix(10);
    id = id.substr(0, id.find('['));
    return id == "command_block" || id == "repeating_command_block" || id == "chain_command_block";
}

std::optional<Placement> parse_placement(std::span<const std::string_view> args, const VersionBundle& bundle,
                                         bool capture = false) {
    if (args.empty()) return {};
    Placement result;
    result.fill = args.front() == "fill";
    if ((!result.fill && args.front() != "setblock") || args.size() != (result.fill ? 8u : 5u)) return {};
    if (!result.from.parse(args.subspan(1, 3), bundle, capture, capture)) return {};
    if (result.fill) {
        if (!result.to.parse(args.subspan(4, 3), bundle, capture, capture)) return {};
        // A mixed absolute and relative extent depends on the caller.
        const auto span = [](Axis a, Axis b) -> std::int64_t {
            if (a.relative != b.relative) return 1;
            return std::min<std::int64_t>(max_writes + 1, std::abs(std::int64_t{a.value} - b.value) + 1);
        };
        const auto& a = result.from;
        const auto& b = result.to;
        // Local coordinates depend on the chosen orientation. Stored
        // operations check the live rule after verifying the endpoints.
        if (!capture && !a.local && !b.local &&
            std::cmp_greater(span(a.x, b.x) * span(a.y, b.y) * span(a.z, b.z), max_writes)) return {};
    } else {
        result.to = result.from;
    }

    const auto* mapping = evidence::ContentMapping::for_game_version(bundle.schema.content_release);
    const auto* tables = protocol::ContentTables::for_protocol(bundle.protocol);
    if (!mapping || !tables) return {};
    const bool placement = bundle.rules && has_player_rules(bundle.rules->id);
    auto token = args.back();
    std::optional<protocol::nbt::Tag> cell_data;
    if (const auto brace = token.find('{'); brace != token.npos) {
        if (!bundle.rules || bundle.rules->id != portal_rules) return {};
        const auto id = token.substr(0, brace);
        if (programmable(id)) {
            const auto data = storage_literal(token.substr(brace), bundle.protocol == 772);
            if (!data) return {};
            const auto bare = id.substr(0, id.find('['));
            auto m = read_command_data(*data, bundle.protocol, true,
                                       bare == "chain_command_block" || bare == "minecraft:chain_command_block");
            if (!m) return {};
            result.program = CommandRecord(std::move(*m));
        } else if (trial_device(id) || excavation(id) || hive_id(id) || heart_id(id) || editable(id)) {
            if ((result.fill && (trial_device(id) || editable(id))) || capture) return {};
            auto value = storage_literal(token.substr(brace), bundle.protocol == 772);
            if (!value) return {};
            cell_data.emplace(std::move(*value));
        } else {
            if (result.fill || !configured_spawner(token)) return {};
            result.spawner = parse_spawner(token.substr(brace), bundle.protocol == 772);
            if (!result.spawner && !capture) {
                const auto data = storage_literal(token.substr(brace), bundle.protocol == 772);
                if (data) result.spawner = parse_spawner(*data, result.plan);
            }
            if (!result.spawner || (capture && result.spawner->extended())) return {};
        }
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
        if (!spec || (!programmable(spec->id) &&
            !(bundle.rules->id == portal_rules && (editable(spec->id) || trial_device(spec->id) || excavation(spec->id) || hive_id(spec->id) || heart_id(spec->id))) &&
            std::ranges::find(defaults, spec->id) == std::end(defaults))) return {};
        const auto state = tables->state_id(spec->id, spec->properties);
        if (!state) return {};
        const auto full = tables->notation(*state);
        if (!full) return {};
        block = mapping->block(*full);
    }
    if (!block) return {};
    if (result.program && !gameplay::command_cell::mode(*block)) return {};
    if (cell_data && gameplay::editor_cell::kind(*block) != gameplay::editor_cell::Kind::none) {
        auto fields = read_editor_data(*cell_data, *block, bundle.protocol);
        if (!fields) return {};
        // The mode of the data decides about the block.
        if (const auto* s = fields->structure()) result.state = gameplay::editor_cell::with_mode(s->mode).raw();
        else result.state = block->raw();
        result.editor = std::move(*fields);
        return result;
    }
    if (cell_data) {
        if (!gameplay::trial_cell::block(*block) && !gameplay::brushable(*block) && !gameplay::hive_block(*block) && !gameplay::heart_block(*block)) return {};
        const auto* codec = protocol::ComponentCodec::for_protocol(bundle.protocol);
        if (!codec) return {};
        std::optional<protocol::ComponentContext> context;
        std::optional<nested_argument::Components> items;
        const auto read = [&](const protocol::nbt::Tag& tag) {
            if (!items) {
                context.emplace(component_context(bundle));
                items.emplace(nested_argument::Components{*tables, *codec, *context});
            }
            return items->stack(tag);
        };
        if (gameplay::heart_block(*block)) {
            const auto cell = read_heart(*cell_data, bundle.protocol);
            if (!cell) return {};
            result.heart = cell->heart;
        } else if (gameplay::hive_block(*block)) {
            const auto cell = read_hive(*cell_data, bundle.protocol, true);
            if (!cell) return {};
            result.hive = cell->hive;
        } else if (gameplay::brushable(*block)) {
            const auto cell = read_excavation(*cell_data, bundle.protocol, read);
            if (!cell) return {};
            result.treasure = cell->treasure;
        } else {
            const auto device = read_trial_cell(bundle, *cell_data, *block, read);
            if (!device) return {};
            result.device = device->trial;
        }
    }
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

bool can_select(std::string_view token, bool multiple, const VersionBundle& bundle) {
    if (valid_execution_target(token, multiple)) return true;
    const auto* tables = protocol::ContentTables::for_protocol(bundle.protocol);
    return tables && !selector::check(token, *tables, multiple);
}

// Where the official parser stops reading a malformed `teleport` or `rotate`.
CommandFailure misread_transport(std::string_view text, std::span<const std::string_view> args) {
    const auto at = [&](std::size_t i) { return static_cast<std::size_t>(args[i].data() - text.data()); };
    const auto end = at(args.size() - 1) + args.back().size();
    const bool turn = args.front() == "rotate";
    const auto facing = turn ? 2u : 5u;
    if (args.size() == 1 || (turn && args.size() == 2) || (args.size() == facing + 1 && args.back() == "facing") ||
        (args.size() == facing + 2 && args[facing] == "facing" && args.back() == "entity"))
        return {"command.unknown.command", {}, end};
    if (turn && args.size() == 3) return {"argument.rotation.incomplete", {}, at(2)};
    // After a target, the first coordinate still reads as a destination.
    if (!turn && args.size() > 3 && args[1].starts_with('@')) return {"command.unknown.argument", {}, at(3)};
    return {"command.unknown.argument", {}, at(args.size() - 1)};
}

// The official diagnostic of a refused entity argument inside the command.
// An entry of a pack's registry that a command names and no pack has.
CommandFailure unknown_entry(bool modern, const std::string& name, std::string registry, std::size_t cursor) {
    if (modern) return {"argument.resource_or_id.no_such_element", {name, std::move(registry)}, cursor};
    return {"argument.resource_or_id.failed_to_parse", {"Failed to get element ResourceKey[" + registry + " / " + name + "]"}, cursor};
}

void explain_target(std::string_view text, std::string_view token, const protocol::ContentTables& tables,
                    bool multiple, bool players, CommandSource::ItemError* error) {
    if (!error) return;
    auto fault = selector::check(token, tables, multiple, players);
    if (!fault) return;
    CommandFailure failure{std::string(fault->key), {}, fault->whole ? 0 : token.data() - text.data() + fault->offset};
    if (!fault->detail.empty()) failure.arguments.emplace_back(std::move(fault->detail));
    if (!fault->expected.empty()) failure.arguments.emplace_back(std::move(fault->expected));
    error->failure = std::move(failure);
}

bool valid_score_target(std::string_view holder, bool multiple, const VersionBundle& bundle) {
    return holder.starts_with('@') ? can_select(holder, multiple, bundle) : valid_score_holder(holder);
}

struct ScoreCondition {
    ScoreKey target;
    enum Test { matches, equal, less, greater, at_most, at_least } test{matches};
    std::optional<ScoreKey> other{};
    IntegerRange range{};

    static std::optional<ScoreCondition> parse(std::span<const std::string_view>& args, const VersionBundle& bundle) {
        const auto valid = [&](std::string_view holder, std::string_view id) {
            return valid_score_target(holder, false, bundle) && valid_score_objective(id);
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
    bool actor;
};

enum class Relation { origin, owner, attacker, target, vehicle, controller, passengers, leasher };
constexpr std::pair<std::string_view, Relation> relations[]{
    {"origin", Relation::origin}, {"owner", Relation::owner}, {"attacker", Relation::attacker}, {"target", Relation::target},
    {"vehicle", Relation::vehicle}, {"controller", Relation::controller}, {"passengers", Relation::passengers},
    {"leasher", Relation::leasher}};

// "positioned over" takes the height of a column and keeps x and z.
enum class Surface : std::uint8_t { world_surface, motion_blocking, motion_blocking_no_leaves, ocean_floor };
constexpr std::pair<std::string_view, Surface> surfaces[]{
    {"world_surface", Surface::world_surface}, {"motion_blocking", Surface::motion_blocking},
    {"motion_blocking_no_leaves", Surface::motion_blocking_no_leaves}, {"ocean_floor", Surface::ocean_floor}};
struct Over { Surface surface; };
// "summon <type>" creates one entity for each source and continues as it.
struct Birth { std::string type; };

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
            if (bit == 2) return gameplay::entity_level(bundle, bundle.world, out);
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

struct AreaTest {
    Position end, destination;
    bool masked{};
};

struct BiomeTest {
    std::string id;
    bool tag;

    static bool registered(const VersionBundle& bundle, std::string_view id) {
        const auto* registries = synced_registries(bundle.schema.registries);
        return registries && registry_index(*registries, "minecraft:worldgen/biome", id).has_value();
    }
};

struct DataTest {
    enum class Kind { storage, block, player, entity } kind;
    std::string id;
    nbt_path::Path path;
};

// A predicate of a pack by its name, or one written out in the command.
struct PredicateTest {
    std::string id;
    std::shared_ptr<const auth::Json> own{};
};

struct FunctionTest { std::size_t id; };
struct Condition {
    Position pos;
    std::variant<std::monostate, evidence::StateSpec, std::shared_ptr<const BlockArgument>, DimensionId, ScoreCondition, EntityTest,
                 InventoryTest, DataTest, BiomeTest, AreaTest, PredicateTest, FunctionTest> target;
    bool unless{};
};

using Ids = std::map<std::string, std::size_t>;

std::optional<std::size_t> function_id(std::string_view id, const Ids& ids) {
    const bool tag = id.starts_with('#');
    if (tag) id.remove_prefix(1);
    auto name = function_name(id);
    if (tag && name) name->insert(0, "#");
    const auto found = name ? ids.find(*name) : ids.end();
    if (found == ids.end()) return {};
    return found->second;
}
struct ScoreLine {
    std::string text;
};

struct StoreScore {
    ScoreKey target;
    bool success{};
};

std::optional<double> scale_value(std::string_view text) {
    double scale{};
    const auto end = text.data() + text.size();
    const auto [last, ec] = std::from_chars(text.data(), end, scale, std::chars_format::fixed);
    if (ec != std::errc{} || last != end || !std::isfinite(scale)) return {};
    return scale;
}

struct DataRead {
    DataTest test;
    Position pos;
    std::string path;
    std::optional<std::string> scale;
};

// Both guard and query forms put the source type at index two. Parse
// the selector and path once and retain owned text for compiled packs.
std::expected<DataRead, std::string_view> parse_data(std::string_view text, std::span<const std::string_view>& args,
                                                     const VersionBundle& bundle, CommandSource::ItemError* error,
                                                     bool query, bool arguments = false) {
    using Kind = DataTest::Kind;
    if (args.size() < 4 || !bundle.rules || bundle.rules->id != portal_rules)
        return std::unexpected("expected a data source under v15");
    const auto head = args[2] == "block" ? 6u : 4u;
    if (args.size() < head || (!query && args.size() == head))
        return std::unexpected("expected a data path under v15");
    Position pos;
    Kind kind;
    std::string id;
    if (args[2] == "storage") {
        kind = Kind::storage;
        if (!args[3].contains(':')) id = "minecraft:";
        else if (args[3].starts_with(':')) id = "minecraft";
        id += args[3];
        if (!valid_storage_id(id)) return std::unexpected("invalid storage identifier");
    } else if (args[2] == "block") {
        kind = Kind::block;
        if (!pos.parse(args.subspan(3, 3), bundle))
            return std::unexpected("invalid data position");
    } else if (args[2] == "entity") {
        const auto* tables = protocol::ContentTables::for_protocol(bundle.protocol);
        if (!tables) return std::unexpected("unknown entity registry");
        id = args[3];
        const auto entity = validate_entity_target(id, *tables, false, true);
        if (!entity && entity.error() == EntityTargetError::not_applicable && valid_execution_target(id, false))
            kind = Kind::player;
        else if (entity || !selector::check(id, *tables, false)) kind = Kind::entity;
        else {
            explain_target(text, args[3], *tables, false, false, error);
            return std::unexpected("expected one entity");
        }
    } else return std::unexpected("unknown data source");
    args = args.subspan(head);
    DataRead read{{kind, std::move(id), {}}, pos, {}, {}};
    if (args.empty()) {
        if (kind == Kind::player && !arguments) return std::unexpected("a complete player record is unavailable");
        return read;
    }
    const auto* first = args.front().data();
    auto path = nbt_path::parse(text.substr(first - text.data()));
    // A filter on the root needs the whole of it, which a player does not have.
    if (!path || ((kind == Kind::player || (kind != Kind::storage && path->front().kind == nbt_path::Step::field)) && path->front().key.empty()))
        return std::unexpected("invalid data path");
    const auto length = path->back().prefix;
    read.test.path = std::move(*path);
    while (!args.empty() && args.front().data() < first + length) args = args.subspan(1);
    if (query) {
        read.path.assign(first, length);
        if (args.size() > 1 || (!args.empty() && !scale_value(args.front())))
            return std::unexpected("invalid data scale");
        if (!args.empty()) read.scale = args.front();
    }
    return read;
}

struct BlockTarget {
    Position position;
    StoreBlock::Field field{};
    StoreNumber type{};
    double scale{};
    bool success{};
};

struct StoreStorage {
    StorePath path;
    bool success;
};

// Only the path, type and scale of `number` count.
struct StoreEntity {
    std::string token;
    StorePath number;
    nbt_path::Path path;
    bool success{};
};

// Unlike an ordinary "run", a return redirect ends the current
// function even if the command after it selects no targets.
struct ReturnRun {};
struct LiteralReturn { bool success; std::int32_t value; };

using Modifier = std::variant<Position, Origin, Facing, Rotation, Anchor, Align,
                              Condition, ExecutionPlayer, Relation, Over, Birth, DimensionId, StoreScore, StoreStorage, StoreEntity, BlockTarget, ReturnRun>;
bool store_modifier(const Modifier& op) {
    return std::holds_alternative<StoreScore>(op) || std::holds_alternative<StoreStorage>(op) ||
           std::holds_alternative<StoreEntity>(op) || std::holds_alternative<BlockTarget>(op);
}

// Some recordings establish dispatch and success but do not expose the
// numeric result. Keep a result consumer from observing a guessed value.
bool needs_number(const Modifier& op) {
    if (const auto* score = std::get_if<StoreScore>(&op)) return !score->success;
    if (const auto* storage = std::get_if<StoreStorage>(&op)) return !storage->success;
    if (const auto* entity = std::get_if<StoreEntity>(&op)) return !entity->success;
    if (const auto* block = std::get_if<BlockTarget>(&op)) return !block->success;
    return std::holds_alternative<ReturnRun>(op);
}

// Once a modifier can yield any number of sources, official servers keep the
// failures of the rest to themselves (tests/fixtures/commands/cond-*.txt).
bool can_fork(std::span<const Modifier> modifiers, bool terminal) {
    for (const auto& op : modifiers) {
        if (std::holds_alternative<ExecutionPlayer>(op) || std::holds_alternative<Relation>(op)) return true;
        if (std::holds_alternative<Condition>(op) && !(terminal && &op == &modifiers.back())) return true;
    }
    return false;
}

struct StorageOperation {
    storage_syntax::Instruction command;
    std::optional<DataRead> input{};
    std::optional<Position> block{};
    std::string entity{}; // a selector or a name
};
using StorageAction = std::shared_ptr<const StorageOperation>;
using CallInput = std::variant<protocol::nbt::Tag, DataRead>;
using MacroLine = std::shared_ptr<const function_macro::Line>;

struct AttributeLine { std::string text; };

struct BarLine {
    std::variant<view::BossRead, BossMutation> command;
    std::string target{};
    std::string dynamic{}; // the whole command if its name depends on the frame
};

struct ForceLine { std::string text; };
struct BorderLine { std::string text; };
struct EffectLine { std::string text; };

struct BlockLine {
    std::shared_ptr<const std::string> text;
};
using Setting = CommandReport::Setting;

std::optional<Setting> parse_setting(std::span<const std::string_view> words, const VersionBundle& bundle,
                                     bool minecarts) {
    if (!bundle.rules || bundle.rules->id != portal_rules) return {};
    if (words.front() == "gamerule") {
        if (words.size() != 2 && words.size() != 3) return {};
        const auto* def = bundle.schema.game_rule(words[1]);
        if (!def || !gameplay::game_rule_enabled(*def, minecarts)) return {};
        SetGameRule setting{std::string(words[1]), 0};
        if (words.size() == 2) return Setting{setting, true};
        const auto arg = words[2];
        if (def->type == GameRuleType::boolean) {
            if (arg != "true" && arg != "false") return {};
            setting.value = arg == "true";
        } else {
            const auto* end = arg.data() + arg.size();
            const auto [stop, ec] = std::from_chars(arg.data(), end, setting.value);
            if (ec != std::errc{} || stop != end) return {};
        }
        return Setting{std::move(setting)};
    }
    if (words.front() == "difficulty" && words.size() == 1) return Setting{SetDifficulty{}, true};
    if (words.size() != 2) return {};
    static constexpr std::string_view levels[]{"peaceful", "easy", "normal", "hard"};
    static constexpr std::string_view modes[]{"survival", "creative", "adventure", "spectator"};
    const bool difficulty = words.front() == "difficulty";
    const auto& choices = difficulty ? levels : modes;
    const auto match = std::ranges::find(choices, words[1]);
    if (match == std::end(choices)) return {};
    const auto id = static_cast<std::uint8_t>(match - choices);
    if (difficulty) return Setting{SetDifficulty{id}};
    return Setting{SetDefaultGameMode{id}};
}

struct StatusLine {
    std::string token;
    std::variant<PlayerMode, PlayerEffect, PlayerHurt> change;
    bool clear_all{};
};

std::optional<StatusLine> parse_status(std::span<const std::string_view> args, const VersionBundle& bundle) {
    StatusLine line{};
    if (args.front() == "gamemode") {
        if (args.size() != 2 && args.size() != 3) return {};
        static constexpr std::string_view names[]{"survival", "creative", "adventure", "spectator"};
        const auto mode = std::ranges::find(names, args[1]);
        if (mode == std::end(names)) return {};
        const auto id = static_cast<std::uint8_t>(mode - names);
        line.token = args.size() == 3 ? args[2] : "@s";
        line.change = PlayerMode{{}, id, id == 2};
    } else if (args.front() == "kill") {
        if (args.size() > 2) return {};
        line.token = args.size() == 2 ? args[1] : "@s";
        line.change = PlayerHurt{{}, std::numeric_limits<float>::max(), static_cast<std::uint8_t>(gameplay::Harm::kill)};
    } else {
        if (args.size() < 2 || args.size() > 7) return {};
        const bool give = args[1] == "give";
        if (give ? args.size() < 4 : (args[1] != "clear" || args.size() > 4)) return {};
        line.token = args.size() >= 3 ? args[2] : "@s";
        line.clear_all = args.size() < 4;
        PlayerEffect effect{};
        if (!line.clear_all) {
            const auto id = gameplay::effects::id(args[3]);
            if (!id) return {};
            effect.id = *id;
        }
        if (give) {
            const auto number = [&](std::size_t i, int low, int high, std::int32_t& value) {
                const auto* end = args[i].data() + args[i].size();
                const auto [stop, ec] = std::from_chars(args[i].data(), end, value);
                return ec == std::errc{} && stop == end && value >= low && value <= high;
            };
            const bool instant = gameplay::effects::instant(effect.id);
            effect.duration = instant ? 1 : 600;
            if (args.size() >= 5) {
                if (args[4] == "infinite") effect.duration = gameplay::effects::infinite;
                else if (!number(4, 1, 1'000'000, effect.duration)) return {};
                else if (!instant) effect.duration *= 20;
            }
            if (args.size() >= 6 && !number(5, 0, 255, effect.amplifier)) return {};
            if (args.size() == 7) {
                if (args[6] != "true" && args[6] != "false") return {};
                effect.hidden = args[6] == "true";
            }
        }
        line.change = effect;
    }
    if (!valid_execution_target(line.token, true)) {
        const auto* tables = protocol::ContentTables::for_protocol(bundle.protocol);
        if (args.front() == "gamemode" || !tables || selector::check(line.token, *tables, true)) return {};
    }
    return line;
}
struct ExperienceLine {
    std::string target;
    std::int32_t amount{};
    bool query{}, levels{}, set{};
};
struct TransportLine {
    std::string text;
};
struct SpawnPointLine {
    std::string text;
};

struct LootLine {
    LootGrant::Mode mode;
    std::string player{}, table{};
    std::shared_ptr<const auth::Json> own{}; // The table itself in place of its name.
    std::array<std::string, 3> axes{};
    std::optional<Position> mine{};
    std::uint16_t first{};
    std::optional<std::uint32_t> count{};
};
struct InventoryLine {
    std::string text;
    std::size_t at{}; // Where the text begins in the whole command.
};
struct SummonLine {
    std::string text;
};
// Queries and staged commands answered by the session.
struct SessionRead {
    std::string text;
    bool grant_criterion{};
};
struct Locate {
    std::string name;
    bool place{}; // a point of interest, no structure
};
struct Step {
    std::vector<Modifier> modifiers;
    std::variant<std::monostate, Placement, std::size_t, Calendar, TemplatePlacement, ScoreLine, TeamLine,
                 DataRead, StorageAction, LiteralReturn, MacroLine, Locate, SummonLine, InventoryLine, LootLine, SessionRead, Setting, StatusLine, ExperienceLine, SpawnPointLine, TransportLine, ForceLine, BorderLine, AttributeLine, std::shared_ptr<const BarLine>, EffectLine, BlockLine,
                 std::shared_ptr<const OperationLine>, CommandFailure> action;
    std::shared_ptr<const CallInput> arguments{};
};

std::expected<Step, std::string> parse_step(std::string_view text, std::span<const std::string_view> args,
                                                const VersionBundle& bundle, const Ids& ids, const Templates& models,
                                                const data::DataPacks* packs,
                                                const protocol::ComponentContext* context,
                                                CommandSource::ItemError* error = nullptr, bool expanded = false,
                                                std::uint8_t permission = 4, bool asks_world = false, bool spoken = false,
                                                bool operations = false) {
    Step step;
    if (args.empty()) return std::unexpected("empty command");
    // Any part of the text can become one NBT string.
    if (!protocol::nbt::encodable(text)) return std::unexpected("command too long");
    // A redirected execute continues with the same frame and authority.
    // Flatten it here so all modifiers and the leaf are still validated
    // before an empty branch can skip any part of the command.
    std::size_t redirects{};
    while (args.front() == "execute" || args.front() == "return") {
        if (args.front() == "return") {
            if (!bundle.rules || bundle.rules->id != portal_rules || args.size() < 2)
                return std::unexpected("expected a v15 return value, fail or run command");
            if (args[1] == "run") {
                if (args.size() < 3 || step.modifiers.size() == max_modifiers || ++redirects > max_modifiers)
                    return std::unexpected("expected a return command within the redirect limit");
                step.modifiers.emplace_back(ReturnRun{});
                args = args.subspan(2);
                continue;
            }
            if (args.size() != 2) return std::unexpected("unexpected return arguments");
            LiteralReturn result{args[1] != "fail", 0};
            if (result.success) {
                const auto* end = args[1].data() + args[1].size();
                const auto [last, ec] = std::from_chars(args[1].data(), end, result.value);
                if (ec != std::errc{} || last != end) return std::unexpected("invalid signed return value");
            }
            step.action = result;
            return step;
        }
        if (++redirects > max_modifiers ||
            (redirects > 1 && (!bundle.rules || bundle.rules->id != portal_rules)))
            return std::unexpected("too many or unsupported execute redirects");
        args = args.subspan(1);
        while (!args.empty() && args.front() != "run") {
            if (step.modifiers.size() == max_modifiers) return std::unexpected("too many execute modifiers");
            const bool current = bundle.rules && bundle.rules->id == portal_rules;
            if (args.front() == "store") {
                if (!current || args.size() < 6 || (args[1] != "result" && args[1] != "success"))
                    return std::unexpected("expected store result or success under v15");
                if (args[2] == "block") {
                    BlockTarget target{};
                    if (args.size() < 10 || !target.position.parse(args.subspan(3, 3), bundle, true))
                        return std::unexpected("expected store block coordinates, field, type and scale");
                    constexpr std::string_view fields[]{"SuccessCount", "LastExecution", "TrackOutput",
                        "UpdateLastExecution", "auto", "powered", "conditionMet", "OutputSignal"};
                    constexpr std::string_view types[]{"byte", "short", "int", "long", "float", "double"};
                    auto field = args[6];
                    if (field.size() > 1 && (field.front() == '"' || field.front() == '\'') &&
                        field.back() == field.front()) field = field.substr(1, field.size() - 2);
                    const auto name = std::ranges::find(fields, field);
                    const auto kind = std::ranges::find(types, args[7]);
                    const auto scale = scale_value(args[8]);
                    if (name == std::end(fields) || kind == std::end(types) || !scale)
                        return std::unexpected("unsupported numeric block destination");
                    target.field = static_cast<StoreBlock::Field>(1 + (name - fields));
                    target.type = static_cast<StoreNumber>(1 + (kind - types));
                    target.scale = *scale;
                    target.success = args[1] == "success";
                    step.modifiers.emplace_back(target);
                    args = args.subspan(9);
                    continue;
                }
                if (args[2] == "storage" || args[2] == "entity") {
                    const bool entity = args[2] == "entity";
                    const auto token = args[3];
                    std::string id;
                    if (entity) {
                        if (!can_select(token, false, bundle)) {
                            if (const auto* tables = protocol::ContentTables::for_protocol(bundle.protocol))
                                explain_target(text, token, *tables, false, false, error);
                            return std::unexpected("expected one entity");
                        }
                        id = "minecraft:entity";
                    } else {
                        if (!token.contains(':')) id = "minecraft:";
                        else if (token.starts_with(':')) id = "minecraft";
                        id += token;
                        if (!valid_storage_id(id)) return std::unexpected("invalid storage identifier");
                    }
                    const auto* first = args[4].data();
                    const auto path = nbt_path::parse(text.substr(first - text.data()));
                    if (!path) return std::unexpected("invalid storage path");
                    const auto length = path->back().prefix;
                    const bool success = args[1] == "success";
                    args = args.subspan(5);
                    while (!args.empty() && args.front().data() < first + length) args = args.subspan(1);
                    if (args.size() < 3) return std::unexpected("expected storage type, scale and command");
                    constexpr std::string_view types[]{"byte", "short", "int", "long", "float", "double"};
                    const auto type = std::ranges::find(types, args[0]);
                    const auto scale = scale_value(args[1]);
                    if (type == std::end(types) || !scale) return std::unexpected("invalid storage type or scale");
                    StorePath destination{std::move(id), std::string(first, length),
                                          static_cast<StoreNumber>(1 + (type - types)), *scale};
                    if (!destination.valid()) return std::unexpected("invalid storage destination");
                    if (entity) step.modifiers.emplace_back(StoreEntity{std::string(token), std::move(destination), *path, success});
                    else step.modifiers.emplace_back(StoreStorage{std::move(destination), success});
                    args = args.subspan(2);
                    continue;
                }
                if (args[2] != "score" || !valid_score_target(args[3], true, bundle) ||
                    !valid_score_objective(args[4]))
                    return std::unexpected("expected store result or success score <holders> <objective> under v15");
                step.modifiers.emplace_back(StoreScore{{args[3], args[4]}, args[1] == "success"});
                args = args.subspan(5);
                continue;
            }
            if (current && args.size() >= 2 && args.front() == "summon") {
                std::string id;
                if (!args[1].contains(':')) id = "minecraft:";
                else if (args[1].starts_with(':')) id = "minecraft";
                id += args[1];
                const auto* tables = protocol::ContentTables::for_protocol(bundle.protocol);
                if (!protocol::valid_identifier(id) || !tables) return std::unexpected("invalid entity type");
                if (!tables->entity_type(id)) {
                    if (error) {
                        *error = {"argument.resource.not_found", args[1].data() - text.data() + args[1].size(), id};
                        error->registry = "minecraft:entity_type";
                    }
                    return std::unexpected("unknown entity type");
                }
                step.modifiers.emplace_back(Birth{std::move(id)});
                args = args.subspan(2);
                continue;
            }
            if (args.front() == "on") {
                if (!current || args.size() < 2) return std::unexpected("expected an execution relation under v15");
                const auto* known = std::ranges::find(relations, args[1], &std::pair<std::string_view, Relation>::first);
                if (known == std::end(relations)) return std::unexpected("unsupported execution relation");
                step.modifiers.emplace_back(known->second);
                args = args.subspan(2);
                continue;
            }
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
                if (!current || args.size() < 2 || !can_select(args[1], true, bundle)) {
                    if (const auto* tables = protocol::ContentTables::for_protocol(bundle.protocol); tables && args.size() > 1)
                        explain_target(text, args[1], *tables, true, false, error);
                    return std::unexpected("expected an execution target under v15");
                }
                const bool group = !can_select(args[1], false, bundle);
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
            if (current && args.size() >= 3 && args.front() == "positioned" && args[1] == "over") {
                const auto* known = std::ranges::find(surfaces, args[2], &std::pair<std::string_view, Surface>::first);
                if (known == std::end(surfaces)) return std::unexpected("expected a heightmap");
                step.modifiers.emplace_back(Over{known->second});
                args = args.subspan(3);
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
            if (error && args.front() != "if" && args.front() != "unless")
                error->failure = CommandFailure{"command.unknown.argument", {}, static_cast<std::size_t>(args.front().data() - text.data())};
            if (args.size() < 3 || (args.front() != "if" && args.front() != "unless"))
                return std::unexpected("expected as, at, in, positioned, align, rotated, anchored, facing, if, unless or run");
            Condition condition;
            condition.unless = args.front() == "unless";
            if (args[1] == "predicate" && current && (args[2].starts_with('{') || args[2].starts_with('['))) {
                auto own = inline_predicate(text, static_cast<std::size_t>(args[2].data() - text.data()), bundle.protocol == 772);
                if (!own) return std::unexpected("expected a predicate");
                if (auto fault = bundle.protocol == 769 ? unknown_entity_data(own->first, bundle.protocol) : std::nullopt) {
                    if (error) error->failure = CommandFailure{"argument.resource_or_id.failed_to_parse", {*fault}, own->second};
                    return std::unexpected(std::move(*fault));
                }
                condition.target = PredicateTest{{}, std::make_shared<const auth::Json>(std::move(own->first))};
                const auto* end = text.data() + own->second;
                while (!args.empty() && args.front().data() < end) args = args.subspan(1);
            } else if (args[1] == "predicate") {
                const auto id = function_name(args[2]);
                if (!id && current && error) {
                    // 1.21.8 reads up to the colon and takes that for data.
                    const auto at = static_cast<std::size_t>(args[2].data() - text.data());
                    const auto colon = std::min(args[2].find(':'), args[2].size());
                    if (bundle.protocol == 769) error->failure = CommandFailure{"argument.resource_or_id.invalid", {}, at};
                    else if (const auto word = args[2].substr(0, colon); !word.empty() && std::ranges::all_of(word, [](char c) { return c >= 'A' && c <= 'Z'; }))
                        error->failure = CommandFailure{"argument.resource_or_id.failed_to_parse",
                            {std::format("Failed to parse either. First: Not a map: \"{0}\"; Second: Not a list: \"{0}\"", word)}, at + colon};
                }
                if (!current || !id) return std::unexpected("expected a named predicate under v15");
                const auto* files = packs ? packs->resources("predicate") : nullptr;
                if (!files || !files->contains(*id)) {
                    if (error) {
                        const auto end = static_cast<std::size_t>(args[2].data() - text.data()) + args[2].size();
                        error->failure = unknown_entry(bundle.protocol == 772, *id, "minecraft:predicate", end);
                    }
                    return std::unexpected("unknown predicate");
                }
                condition.target = PredicateTest{*id};
                args = args.subspan(3);
            } else if (args[1] == "function") {
                const auto id = function_id(args[2], ids);
                // A line may ask for a function that does not exist.
                const bool named = id || ((expanded || spoken || !error) && function_name(args[2].substr(args[2].starts_with('#') ? 1 : 0)));
                if (current && named && spoken && error && args.size() == 3) error->failure = CommandFailure{"command.unknown.command", {}, text.size()};
                if (!current || !named || args.size() == 3)
                    return std::unexpected("expected a known v15 function and a following modifier or run");
                condition.target = FunctionTest{id.value_or(ids.size())};
                args = args.subspan(3);
            } else if (args[1] == "blocks") {
                AreaTest area;
                if (!current || args.size() < 12 || !condition.pos.parse(args.subspan(2, 3), bundle, true) ||
                    !area.end.parse(args.subspan(5, 3), bundle, true) ||
                    !area.destination.parse(args.subspan(8, 3), bundle, true) ||
                    (args[11] != "all" && args[11] != "masked"))
                    return std::unexpected("expected two block corners, a destination and all or masked under v15");
                area.masked = args[11] == "masked";
                condition.target = area;
                args = args.subspan(12);
            } else if (args[1] == "biome") {
                if (!current || args.size() < 6 || !condition.pos.parse(args.subspan(2, 3), bundle, true))
                    return std::unexpected("expected a biome position and id under v15");
                auto value = args[5];
                const bool tag = value.starts_with('#');
                if (tag) value.remove_prefix(1);
                std::string id;
                if (!value.contains(':')) id = "minecraft:";
                else if (value.starts_with(':')) id = "minecraft";
                id += value;
                if (!protocol::valid_identifier(id)) return std::unexpected("invalid biome identifier");
                if (tag ? !packs || !packs->tag("worldgen/biome", id) : !BiomeTest::registered(bundle, id)) {
                    if (error) {
                        *error = {tag ? "argument.resource_tag.not_found" : "argument.resource.not_found",
                                  args[5].data() - text.data() + args[5].size(), id};
                        error->registry = "minecraft:worldgen/biome";
                    }
                    return std::unexpected("unknown biome or tag");
                }
                condition.target = BiomeTest{std::move(id), tag};
                args = args.subspan(6);
            } else if (args[1] == "data") {
                auto read = parse_data(text, args, bundle, error, false);
                if (!read) return std::unexpected(std::string(read.error()));
                condition.pos = read->pos;
                condition.target = std::move(read->test);
            } else if (args[1] == "items") {
                const bool block = args[2] == "block";
                const auto length = block ? 8u : 6u;
                if (!current || args.size() < length) return std::unexpected("expected an inventory test under v15");
                if (block) {
                    if (!condition.pos.parse(args.subspan(3, 3), bundle))
                        return std::unexpected("invalid inventory position");
                } else if (args[2] != "entity" || (!valid_execution_target(args[3], true) && !args[3].starts_with("@e") && !args[3].starts_with("@n"))) {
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
                    if (error) error->failure = item.error().at(start);
                    return std::unexpected("invalid item predicate");
                }
                if (!item->bind(packs, context)) {
                    if (error) error->failure = item->unbound(start, start + consumed);
                    return std::unexpected("unknown item tag");
                }
                condition.target = InventoryTest{block ? std::string{} : std::string(args[3]), *range, std::move(*item)};
                args = args.subspan(length);
                while (!args.empty() && args[0].data() < predicate.data() + consumed) args = args.subspan(1);
            } else if (args[1] == "entity") {
                if (!current) return std::unexpected("expected an entity test under v15");
                const auto* tables = protocol::ContentTables::for_protocol(bundle.protocol);
                if (!tables) return std::unexpected("unknown entity registry");
                const auto actor = validate_entity_target(args[2], *tables, true, true, true);
                const bool player = !actor && actor.error() == EntityTargetError::not_applicable &&
                                    valid_execution_target(args[2], true);
                if (!actor && !player && selector::check(args[2], *tables, true)) {
                    explain_target(text, args[2], *tables, true, false, error);
                    return std::unexpected("invalid entity test");
                }
                condition.target = EntityTest{std::string(args[2]), !player};
                args = args.subspan(3);
            } else if (args[1] == "score") {
                if (!bundle.rules || bundle.rules->id != portal_rules)
                    return std::unexpected("score conditions require the current player rules");
                auto predicate = ScoreCondition::parse(args, bundle);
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
                const auto* tables = protocol::ContentTables::for_protocol(bundle.protocol);
                if (block && bundle.rules && bundle.rules->id == portal_rules && tables) {
                    CommandReader in(text, static_cast<std::size_t>(args[5].data() - text.data()));
                    auto pattern = read_block(in, *tables, packs, true);
                    if (in.ok() && in.cursor() < text.size() && text[in.cursor()] != ' ') in.fail("command.expected.separator");
                    if (!pattern || !in.ok()) {
                        if (error) error->failure = in.failure();
                        return std::unexpected("unknown block or invalid predicate properties");
                    }
                    condition.target = std::make_shared<const BlockArgument>(std::move(*pattern));
                    const auto* end = text.data() + in.cursor();
                    while (!args.empty() && args.front().data() < end) args = args.subspan(1);
                    step.modifiers.emplace_back(std::move(condition));
                    if (args.empty()) return step;
                    continue;
                }
                if (block) {
                    auto name = std::string(args[5]);
                    if (!name.contains(':')) name.insert(0, "minecraft:");
                    auto spec = evidence::parse_state(name);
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
    if (args.front() == "gamemode" || args.front() == "kill" || args.front() == "effect") {
        auto line = parse_status(args, bundle);
        if (!bundle.rules || bundle.rules->id != portal_rules || !line)
            return std::unexpected("expected a valid v15 mode, effect or kill command");
        step.action = std::move(*line);
        return step;
    }
    const auto operation = [&]() -> std::expected<Step, std::string> {
        if (!bundle.rules || bundle.rules->id != portal_rules)
            return std::unexpected("expected a v15 world operation");
        auto line = parse_operation(text, static_cast<std::size_t>(args.front().data() - text.data()), bundle, packs, permission);
        if (line)
            for (const auto& axes : line->positions) {
                const std::array<std::string_view, 3> view{axes[0], axes[1], axes[2]};
                Position position;
                if (!position.parse(view, bundle, true, true)) line = std::unexpected(CommandFailure{"argument.pos.missing.int"});
                if (!line) break;
            }
        if (!line) {
            if (error) error->failure = std::move(line.error());
            return std::unexpected("invalid arguments");
        }
        step.action = std::make_shared<const OperationLine>(std::move(*line));
        return step;
    };
    if (operation_command(args.front())) return operation();
    if (args.front() == "experience" || args.front() == "xp") {
        if (!bundle.rules || bundle.rules->id != portal_rules || args.size() < 4 || args.size() > 5)
            return std::unexpected("expected a v15 experience command");
        ExperienceLine line{std::string(args[2])};
        line.query = args[1] == "query";
        line.set = args[1] == "set";
        if (!valid_execution_target(args[2], !line.query) ||
            (!line.query && !line.set && args[1] != "add") || (line.query && args.size() != 4))
            return std::unexpected("expected an experience operation and a player");
        const auto unit = line.query ? args[3] : args.size() == 5 ? args[4] : "points";
        if (unit != "levels" && unit != "points") return std::unexpected("expected levels or points");
        line.levels = unit == "levels";
        if (!line.query) {
            const auto* end = args[3].data() + args[3].size();
            const auto [stop, ec] = std::from_chars(args[3].data(), end, line.amount);
            if (ec != std::errc{} || stop != end || (line.set && line.amount < 0))
                return std::unexpected("invalid experience amount");
        }
        step.action = std::move(line);
        return step;
    }
    if (error && permission >= 3 && args.front() == "debug" && bundle.rules && bundle.rules->id == portal_rules) {
        CommandReader in(text, static_cast<std::size_t>(args.front().data() - text.data()));
        (void)in.token();
        in.need();
        const auto verb = in.literal({"start", "stop", "function"});
        if (verb == 2) {
            in.need();
            (void)in.token();
        }
        in.finish();
        if (!in.ok()) {
            error->failure = in.failure();
            return std::unexpected("invalid debug command");
        }
        if (verb != 2 && !std::ranges::all_of(step.modifiers, store_modifier))
            return std::unexpected("expected an unbranched profile command");
        step.action = SessionRead{std::string(text.substr(args.front().data() - text.data()))};
        return step;
    }
    // Single session actions may have stores. Never run a session change
    // speculatively in a fork or while compiling a pack function.
    const bool session_action = error && permission >= 2 && std::ranges::all_of(step.modifiers, store_modifier) &&
        (args.front() == "reload" || args.front() == "datapack" ||
         (args.front() == "recipe" && args.size() == 4 && (args[1] == "give" || args[1] == "take") &&
          valid_execution_target(args[2], true) && (args[3] == "*" || protocol::valid_identifier(args[3]))) ||
         (args.front() == "advancement" && args.size() >= 4 && (args[1] == "grant" || args[1] == "revoke") &&
          valid_execution_target(args[2], true) &&
          (args[3] == "everything" ? args.size() == 4 :
           (args.size() == 5 || (args.size() == 6 && args[3] == "only")) &&
               (args[3] == "only" || args[3] == "from" || args[3] == "through" || args[3] == "until") &&
               protocol::valid_identifier(args[4]))));
    const bool grant = !error && !expanded && step.modifiers.empty() && args.size() == 6 &&
        args[0] == "advancement" && args[1] == "grant" && args[2] == "@s" && args[3] == "only" &&
        protocol::valid_identifier(args[4]);
    if (session_action || grant || (args.front() == "seed" && args.size() == 1) ||
        (bundle.protocol == 772 && args.front() == "version" && args.size() == 1 && permission >= 2 &&
         !std::ranges::any_of(step.modifiers, needs_number)) ||
        (args.front() == "help" && !std::ranges::any_of(step.modifiers, needs_number)) ||
        (args.front() == "list" && (args.size() == 1 || (args.size() == 2 && args[1] == "uuids")))) {
        if (!bundle.rules || bundle.rules->id != portal_rules) return std::unexpected("expected a v15 session query");
        step.action = SessionRead{std::string(text.substr(args.front().data() - text.data())), grant};
        return step;
    }
    if (args.front() == "tp" || args.front() == "teleport" || args.front() == "rotate") {
        const bool turn = args.front() == "rotate";
        const auto n = args.size();
        const auto facing = turn ? 2u : 5u;
        const bool look = n > facing && args[facing] == "facing";
        const bool valid_look = look && n > facing + 1 &&
            (args[facing + 1] == "entity" ? ((n == facing + 3 || (n == facing + 4 &&
                (args.back() == "feet" || args.back() == "eyes"))) && can_select(args[facing + 2], false, bundle)) :
                n == facing + 4);
        const bool portal = bundle.rules && bundle.rules->id == portal_rules;
        const bool form = look ? valid_look : turn ? n == 4 : n == 2 || n == 3 || n == 4 || n == 5 || n == 7;
        if (!bundle.rules || bundle.rules->id != portal_rules || !form ||
            ((turn || n == 3 || n >= 5) && !can_select(args[1], !turn, bundle)) ||
            (n <= 3 && !can_select(args.back(), false, bundle))) {
            if (error && portal) error->failure = misread_transport(text, args);
            return std::unexpected("expected a valid teleport or rotation");
        }
        step.action = TransportLine{std::string(text.substr(args.front().data() - text.data()))};
        return step;
    }
    if (args.front() == "setworldspawn") {
        if (!bundle.rules || bundle.rules->id != portal_rules ||
            (args.size() != 1 && args.size() != 4 && args.size() != 5))
            return std::unexpected("expected an optional world spawn position and angle");
        step.action = SpawnPointLine{std::string(text.substr(args.front().data() - text.data()))};
        return step;
    }
    if (args.front() == "spawnpoint") {
        if (!bundle.rules || bundle.rules->id != portal_rules ||
            (args.size() != 1 && args.size() != 2 && args.size() != 5 && args.size() != 6) ||
            (args.size() > 1 && !valid_execution_target(args[1], true)))
            return std::unexpected("expected an optional player, spawn position and angle");
        step.action = SpawnPointLine{std::string(text.substr(args.front().data() - text.data()))};
        return step;
    }
    if (args.front() == "loot") {
        using Mode = LootGrant::Mode;
        if (!bundle.rules || bundle.rules->id != portal_rules || args.size() < 5)
            return std::unexpected("expected a v15 loot command");
        LootLine line{Mode::give};
        std::size_t next = 3;
        if (args[1] == "give") {
            if (!valid_execution_target(args[2], true)) return std::unexpected("expected loot recipients");
            line.player = args[2];
        } else if (args[1] == "replace" && args[2] == "entity" && args.size() >= 7) {
            const auto* tables = protocol::ContentTables::for_protocol(bundle.protocol);
            if (!tables || (args[3].starts_with('@') && selector::check(args[3], *tables, true))) {
                if (tables) explain_target(text, args[3], *tables, true, false, error);
                return std::unexpected("invalid loot target");
            }
            line.mode = Mode::replace_entity;
            line.player = args[3];
            const auto slot = parse_item_slot(args[4], bundle.protocol == 772);
            if (!slot) return std::unexpected("invalid loot slot");
            line.first = static_cast<std::uint16_t>(slot->number);
            next = 5;
            if (args[next] != "loot") {
                const auto word = args[next++];
                const auto end = word.data() + word.size();
                const auto [stop, ec] = std::from_chars(word.data(), end, line.count.emplace());
                if (ec != std::errc{} || stop != end || *line.count > StoredPlacement::max_cells)
                    return std::unexpected("invalid loot slot count");
            }
            if (args.size() < next + 2) return std::unexpected("expected a loot table");
        } else if ((args[1] == "spawn" || args[1] == "insert") && args.size() >= 7) {
            line.mode = args[1] == "spawn" ? Mode::spawn : Mode::insert;
            for (unsigned i = 0; i < 3; ++i) line.axes[i] = args[i + 2];
            next = 5;
        } else return std::unexpected("expected a loot destination");
        if (line.mode == Mode::spawn && args[next] == "mine") {
            if (args.size() != next + 5 || !line.mine.emplace().parse(args.subspan(next + 1, 3), bundle) ||
                (args.back() != "diamond_pickaxe" && args.back() != "minecraft:diamond_pickaxe"))
                return std::unexpected("expected a block position and diamond pickaxe");
            step.action = std::move(line);
            return step;
        }
        if (args[next++] != "loot") return std::unexpected("expected a loot table source");
        auto id = args[next];
        if (id.starts_with('{')) {
            auto own = inline_predicate(text, static_cast<std::size_t>(id.data() - text.data()), bundle.protocol == 772);
            if (!own || own->second != text.size()) return std::unexpected("expected a loot table");
            const auto* pools = own->first.find("pools");
            if (line.mode == Mode::replace_entity || (!own->first.members().empty() && (own->first.members().size() != 1 || !pools ||
                pools->kind() != auth::Json::Kind::array || !pools->items().empty())))
                line.own = std::make_shared<const auth::Json>(std::move(own->first));
        } else {
            if (id.starts_with(':')) id.remove_prefix(1);
            line.table = id.contains(':') ? std::string(id) : "minecraft:" + std::string(id);
            if (args.size() != next + 1 || !valid_storage_id(line.table))
                return std::unexpected("invalid loot table identifier");
            if (const auto* files = packs ? packs->resources("loot_table") : nullptr; files && !files->contains(line.table)) {
                if (error) error->failure = unknown_entry(bundle.protocol == 772, line.table, "minecraft:loot_table",
                                                          static_cast<std::size_t>(args[next].data() - text.data()) + args[next].size());
                return std::unexpected("unknown loot table");
            }
        }
        step.action = std::move(line);
        return step;
    }
    if (args.front() == "item") {
        const bool modify = args.size() >= 6 && args[1] == "modify" && (args[2] != "block" || args.size() >= 8);
        if (!bundle.rules || bundle.rules->id != portal_rules || (!modify && (args.size() < 7 || args[1] != "replace")) ||
            (args[2] != "block" && (args[2] != "entity" || (!valid_execution_target(args[3], true) && !args[3].starts_with("@e") &&
                                                      !args[3].starts_with("@n")))))
            return std::unexpected("expected a v15 item replacement or modification");
        // A name of several slots is known, but not to this command.
        const auto one_slot = [&](std::size_t i) {
            if (i >= args.size() || parse_item_slot(args[i], bundle.protocol == 772)) return true;
            const auto word = args[i];
            if (error) *error = {parse_item_slots(word, bundle.protocol == 772) ? "slot.only_single_allowed" : "slot.unknown",
                                 static_cast<std::size_t>(word.data() - text.data()) + word.size(), std::string(word)};
            return false;
        };
        const std::size_t slot = args[2] == "block" ? 6 : 4;
        if (!one_slot(slot)) return std::unexpected("invalid item slot");
        if (!modify && args.size() > slot + 2 && args[slot + 1] == "from" && !one_slot(slot + (args[slot + 2] == "block" ? 6 : 4)))
            return std::unexpected("invalid item slot");
        step.action = InventoryLine{std::string(text.substr(args.front().data() - text.data())),
                                    static_cast<std::size_t>(args.front().data() - text.data())};
        return step;
    }
    if (args.front() == "give" || args.front() == "clear") {
        if (!bundle.rules || bundle.rules->id != portal_rules ||
            (args.front() == "give" && args.size() < 3) ||
            (args.size() > 1 && !valid_execution_target(args[1], true)))
            return std::unexpected("expected a v15 player inventory command");
        step.action = InventoryLine{std::string(text.substr(args.front().data() - text.data())),
                                    static_cast<std::size_t>(args.front().data() - text.data())};
        return step;
    }
    if (args.front() == "gamerule" || args.front() == "difficulty" || args.front() == "defaultgamemode") {
        const bool minecarts = packs && data::selects_experiment(packs->builtin_experiment(), "minecart_improvements");
        auto setting = parse_setting(args, bundle, minecarts);
        if (!setting) return std::unexpected("invalid rule, difficulty or game mode");
        if (const auto* rule = std::get_if<SetGameRule>(&setting->value); rule && !setting->query) {
            if (const auto limit = gameplay::rule_work_limit(rule->name); rule->value > limit)
                return std::unexpected(std::format("Circuit limits {} to {}", rule->name, limit));
            if (!gameplay::check_game_rule(bundle, *rule, minecarts))
                return std::unexpected("invalid rule, difficulty or game mode");
        }
        step.action = std::move(*setting);
        return step;
    }
    if (bundle.rules && bundle.rules->id == portal_rules) {
        static constexpr std::string_view verbs[]{
            "say", "me", "msg", "tell", "w", "tellraw", "title", "teammsg", "tm"
        };
        if (std::ranges::find(verbs, args.front()) != std::end(verbs)) {
            const bool broadcast = args.front() == "say" || args.front() == "me" ||
                                   args.front() == "teammsg" || args.front() == "tm";
            if (args.size() < (broadcast ? 2u : 3u) || (!broadcast && !valid_execution_target(args[1], true)))
                return std::unexpected("expected a message and valid recipients");
            step.action = BlockLine{std::make_shared<const std::string>(text.substr(args.front().data() - text.data()))};
            return step;
        }
    }
    if (args.front() == "forceload") {
        const auto tail = text.substr(args.front().data() - text.data());
        if (!bundle.rules || bundle.rules->id != portal_rules || permission < 2 || !view::valid_forceload(tail))
            return std::unexpected("expected a supported forced chunk command");
        step.action = ForceLine{std::string(tail)};
        return step;
    }
    if (args.front() == "worldborder") {
        const auto tail = text.substr(args.front().data() - text.data());
        const auto answer = view::border_answer(tail, {}, {}, bundle.protocol >= 770);
        if (!bundle.rules || bundle.rules->id != portal_rules || permission < 2 || (!answer && answer.error().cursor))
            return std::unexpected("expected a world border command");
        step.action = BorderLine{std::string(tail)};
        return step;
    }
    if (attribute_write(args) && permission >= 2) return operation();
    if (args.front() == "attribute") {
        const auto start = static_cast<std::size_t>(args.front().data() - text.data());
        const auto tail = text.substr(start);
        if (!bundle.rules || bundle.rules->id != portal_rules || permission < 2)
            return std::unexpected("expected a supported attribute query");
        if (const auto query = view::parse_attribute(tail, args, bundle.protocol, true); !query) {
            if (error) {
                CommandFailure failure{query.error().reason.find("translate")->text()};
                if (const auto* fields = query.error().reason.find("with"))
                    for (const auto& field : fields->items()) failure.arguments.emplace_back(field.text());
                if (query.error().cursor) failure.cursor = start + *query.error().cursor;
                error->failure = std::move(failure);
            }
            return std::unexpected("expected a supported attribute query");
        }
        step.action = AttributeLine{std::string(tail)};
        return step;
    }
    if (args.front() == "bossbar") {
        if (!bundle.rules || bundle.rules->id != portal_rules || permission < 2 || args.size() < 2)
            return std::unexpected("expected a v15 boss bar command");
        auto tail = text.substr(args.front().data() - text.data());
        BarLine line;
        if (args[1] == "list" || args[1] == "get") {
            auto read = view::boss_read(true, bundle.protocol, tail);
            if (!read) return std::unexpected("invalid boss bar query");
            line.command = std::move(*read);
        } else {
            // Keep only the selector unresolved. An omitted audience is
            // already a valid write that clears the membership.
            if (args.size() == 5 && args[1] == "set" && args[3] == "players") {
                if (!valid_execution_target(args[4], true)) return std::unexpected("invalid boss bar audience");
                line.target = args[4];
                tail = tail.substr(0, args[3].data() + args[3].size() - tail.data());
            }
            const view::ResolveText later = [&](const protocol::nbt::Tag& words) -> std::expected<protocol::nbt::Tag, view::command_feedback::CommandError> {
                line.dynamic = tail;
                return words;
            };
            auto write = view::boss_write(true, bundle.protocol, tail, {}, {}, nullptr, nullptr, &later);
            if (!write) return std::unexpected("invalid boss bar change");
            line.command = std::move(*write);
        }
        step.action = std::make_shared<const BarLine>(std::move(line));
        return step;
    }
    if (args.front() == "stopsound" || args.front() == "particle" || args.front() == "playsound") {
        const auto tail = text.substr(args.front().data() - text.data());
        view::CommandEffect effect{};
        if (!bundle.rules || bundle.rules->id != portal_rules || permission < 2 ||
            view::parse_effect(effect, tail, args, bundle.protocol, 0, 0, {}, context ? *context : protocol::ComponentContext{}) || !valid_execution_target(effect.target, true))
            return std::unexpected("expected a supported effect command");
        step.action = EffectLine{std::string(tail)};
        return step;
    }
    if (args.front() == "locate") {
        if (!bundle.rules || bundle.rules->id != portal_rules || args.size() < 3 ||
            (args[1] != "structure" && args[1] != "poi") || (args[1] == "structure" && args.size() != 3))
            return std::unexpected("expected locate structure <structure> or locate poi <poi> in v15");
        const bool place = args[1] == "poi";
        auto token = args[2];
        const bool tag = token.starts_with('#');
        if (tag) token.remove_prefix(1);
        // The name ends where a letter of names does.
        if (const auto end = token.find_first_not_of("abcdefghijklmnopqrstuvwxyz0123456789_-./:"); place && !tag && end != token.npos) {
            token = token.substr(0, end);
            if (error && !token.contains(':') && !place_types(packs, bundle.protocol, "minecraft:" + std::string(token), false)) {
                *error = {"argument.resource.not_found", static_cast<std::size_t>(token.data() - text.data()) + end, "minecraft:" + std::string(token)};
                error->registry = "minecraft:point_of_interest_type";
            }
            return std::unexpected("unknown point of interest or tag");
        }
        auto id = token.contains(':') ? std::string(token) : "minecraft:" + std::string(token);
        if (!valid_storage_id(id)) return std::unexpected(place ? "invalid point of interest" : "invalid structure name");
        if (place && !place_types(packs, bundle.protocol, id, tag)) {
            if (error) {
                *error = {tag ? "argument.resource_tag.not_found" : "argument.resource.not_found",
                          args[2].data() - text.data() + args[2].size(), id};
                error->registry = "minecraft:point_of_interest_type";
            }
            return std::unexpected("unknown point of interest or tag");
        }
        if (args.size() > 3) {
            if (error) error->failure = CommandFailure{"command.unknown.argument", {}, static_cast<std::size_t>(args[3].data() - text.data())};
            return std::unexpected("expected nothing after the point of interest");
        }
        step.action = Locate{tag ? "#" + id : std::move(id), place};
        return step;
    }
    if (args.front() == "data" && args.size() > 1 && args[1] == "get") {
        auto read = parse_data(text, args, bundle, error, true);
        if (!read) return std::unexpected(std::string(read.error()));
        step.action = std::move(*read);
        return step;
    }
    if (args.front() == "data") {
        if (!bundle.rules || bundle.rules->id != portal_rules)
            return std::unexpected("storage mutations require v15");
        const bool block = args.size() >= 6 && args[2] == "block";
        const bool entity = args.size() >= 5 && args[2] == "entity";
        if (entity && !can_select(args[3], false, bundle)) {
            if (const auto* tables = protocol::ContentTables::for_protocol(bundle.protocol))
                explain_target(text, args[3], *tables, false, false, error);
            return std::unexpected("expected one entity");
        }
        auto parsed = entity ? storage_syntax::parse_entity(text, args, bundle.protocol == 772) : block ? storage_syntax::parse_block(text, args, bundle.protocol == 772)
                            : storage_syntax::parse(text, args, bundle.protocol == 772);
        if (!parsed && error && parsed.error().failure) error->failure = std::move(parsed.error().failure);
        if (!parsed) return std::unexpected(parsed.error().failure ? "malformed data mutation" : "invalid data mutation");
        if (parsed->query) return std::unexpected("invalid data mutation");
        auto op = std::make_shared<StorageOperation>(StorageOperation{std::move(*parsed)});
        if (block && !op->block.emplace().parse(args.subspan(3, 3), bundle))
            return std::unexpected("invalid data target position");
        if (entity) op->entity = args[3];
        if (const auto& input = op->command.source) {
            // Bind the same fields, selectors and coordinates as data
            // get. Its source starts at argument two. Leave substring
            // indices to the storage instruction.
            auto end = input->first + input->count;
            if (!input->path.token.empty()) {
                const auto* stop = args[end].data() + input->path.token.size();
                while (end < args.size() && args[end].data() < stop) ++end;
            }
            const auto first = input->first - 2;
            auto fields = args.subspan(first, end - first);
            auto read = parse_data(text, fields, bundle, error, true);
            if (!read) return std::unexpected(std::string(read.error()));
            op->input = std::move(*read);
        }
        step.action = std::move(op);
        return step;
    }
    const bool capture = std::ranges::any_of(step.modifiers, [](const Modifier& modifier) {
        return store_modifier(modifier) || std::holds_alternative<ReturnRun>(modifier);
    });
    if (args.front() == "summon") {
        if (!bundle.rules || bundle.rules->id != portal_rules ||
            (args.size() != 2 && args.size() < 5) || args[1].empty())
            return std::unexpected("expected a v15 summon and optional coordinates");
        if (args.size() > 5) {
            auto data = snbt::read(text, static_cast<std::size_t>(args[5].data() - text.data()), bundle.protocol == 772);
            if (!data && error) error->failure = std::move(data.error());
            if (!data || data->end != text.size() || data->tag.type() != protocol::nbt::TagType::compound)
                return std::unexpected("expected summon data");
        }
        step.action = SummonLine{std::string(text.substr(args.front().data() - text.data()))};
        return step;
    }
    if (args.front() == "function") {
        if (args.size() < 2) return std::unexpected("expected one function name");
        const auto id = function_id(args[1], ids);
        // In talk_packs a missing function fails at execution, so both
        // stores receive zero.
        std::optional<CommandFailure> missing;
        if (!id && spoken && bundle.rules && bundle.rules->id == portal_rules) {
            const bool tag = args[1].starts_with('#');
            if (auto name = function_name(args[1].substr(tag)))
                missing = CommandFailure{tag ? "commands.function.scheduled.no_functions" : "arguments.function.unknown", {*name}};
        }
        // A line of a pack may call a function that does not exist. Only the
        // call fails (tests/fixtures/commands/talk_joined-*.txt).
        const bool later = expanded || (!error && bundle.rules && bundle.rules->id == portal_rules);
        if (!id && !missing && (!later || !function_name(args[1].substr(args[1].starts_with('#') ? 1 : 0))))
            return std::unexpected("references an unknown function");
        step.action = id.value_or(ids.size());
        if (args.size() > 2) {
            if (!bundle.rules || bundle.rules->id != portal_rules)
                return std::unexpected("function arguments require v15");
            if (args[2] == "with") {
                auto fields = args.subspan(1);
                auto input = parse_data(text, fields, bundle, error, true, true);
                if (!input || input->scale) return std::unexpected("invalid function argument source");
                step.arguments = std::make_shared<CallInput>(std::move(*input));
            } else {
                const auto raw = text.substr(args[2].data() - text.data());
                auto literal = storage_literal(raw, bundle.protocol == 772);
                if (!literal || literal->type() != protocol::nbt::TagType::compound)
                    return std::unexpected("expected a compound argument");
                step.arguments = std::make_shared<CallInput>(std::move(*literal));
            }
        }
        if (missing) {
            step.arguments.reset();
            step.action = std::move(*missing);
        }
    } else if (args.front() == "team") {
        auto team = parse_team(args, bundle);
        if (!bundle.rules || bundle.rules->id != portal_rules || !team)
            return std::unexpected("Expected a valid team command under the current player rules.");
        step.action = std::move(*team);
    } else if (args.front() == "scoreboard" || args.front() == "trigger") {
        if (!bundle.rules || bundle.rules->id != portal_rules)
            return std::unexpected("score statements require the current player rules");
        const auto tail = text.substr(static_cast<std::size_t>(args.front().data() - text.data()));
        // A compiled pack never captures the current roster.
        if (!valid_score_statement(tail, protocol::ContentTables::for_protocol(bundle.protocol)))
            return std::unexpected("expected a valid scoreboard statement");
        step.action = ScoreLine{std::string(tail)};
    } else if (args.front() == "place") {
        // A function that is planned as a whole keeps the templates that
        // need nothing but blocks.
        const auto planned = asks_world || args.size() < 2 || args[1] != "template" || capture ? std::nullopt :
            parse_template(args, bundle, models).transform([](const auto& op) { return std::optional(op); }).value_or(std::nullopt);
        if (!planned && bundle.rules && bundle.rules->id == portal_rules) return operation();
        // Every other command below delivers its result to the frame.
        if (capture) return std::unexpected("this command has no predictable result during admission");
        const auto op = parse_template(args, bundle, models);
        if (!op) return std::unexpected(std::string(op.error()));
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
    } else if (asks_world && operations && args.front() == "fill" && bundle.rules && bundle.rules->id == portal_rules) {
        // The world changes the box as one command, not block by block.
        return operation();
    } else if (auto placement = parse_placement(args, bundle, capture)) {
        step.action = *placement;
    } else if (bundle.rules && bundle.rules->id == portal_rules && (args.front() == "setblock" || args.front() == "fill")) {
        // A compiled placement must validate the cage before any writes.
        // The live operation parser accepts arbitrary block data.
        if (!asks_world && args.front() == "setblock" && args.size() == 5 && configured_spawner(args.back()))
            return std::unexpected("invalid spawner data");
        return operation();
    } else {
        return std::unexpected("uses an unsupported or malformed command");
    }
    return step;
}

const FunctionTest* function_test(const Modifier& modifier) {
    const auto* condition = std::get_if<Condition>(&modifier);
    return condition ? std::get_if<FunctionTest>(&condition->target) : nullptr;
}

// The commands of a function file. A backslash at the end of a line joins the
// next one to it, without the spaces around the break.
struct SourceLines {
    std::string_view rest;
    std::size_t line{};   // where the command begins
    bool open{};          // the file ended behind a backslash
    explicit SourceLines(std::string_view text) : rest(text) {}

    std::optional<std::string_view> next() {
        auto text = take();
        if (!text) return {};
        line = taken;
        if (!text->ends_with('\\')) return text;
        joined.clear();
        while (text && text->ends_with('\\')) {
            joined.append(text->substr(0, text->size() - 1));
            text = take();
        }
        open = !text;
        if (text) joined.append(*text);
        return joined;
    }

private:
    std::size_t taken{};
    bool done{};
    std::string joined;

    // A line ends with \n, \r\n or \r.
    std::optional<std::string_view> take() {
        if (done) return {};
        ++taken;
        const auto end = rest.find_first_of("\r\n");
        auto text = rest.substr(0, end);
        // A line end at the end of the file begins no other line.
        done = end == rest.npos || end + (rest.substr(end).starts_with("\r\n") ? 2 : 1) == rest.size();
        if (!done) rest.remove_prefix(end + (rest.substr(end).starts_with("\r\n") ? 2 : 1));
        const auto blank = [](char c) { return static_cast<unsigned char>(c) <= ' '; };
        while (!text.empty() && blank(text.front())) text.remove_prefix(1);
        while (!text.empty() && blank(text.back())) text.remove_suffix(1);
        return text;
    }
};

// The servers take no longer text for chat, also from a function.
bool overlong_message(std::string_view text, std::span<const std::string_view> words) {
    std::size_t at{};
    if (words.front() == "execute")
        for (at = 1; at < words.size() && words[at - 1] != "run"; ++at) {}
    if (at >= words.size()) return false;
    const auto root = words[at];
    const auto skipped = root == "say" || root == "me" || root == "teammsg" || root == "tm" ? 1u :
                         root == "msg" || root == "tell" || root == "w" ? 2u : 0u;
    if (!skipped || at + skipped >= words.size()) return false;
    return contracts::utf16_length(text.substr(static_cast<std::size_t>(words[at + skipped].data() - text.data()))) > 256;
}

struct Program {
    std::string name;
    std::vector<Step> steps;
    std::vector<std::string> lines; // the commands of the steps, as text
    std::string error;
    bool tag{}, macro{}, forbidden{};
    bool mistaken{}; // official servers leave the function out as well

    void reject(std::size_t line, std::string_view reason) {
        if (error.empty()) error = std::format("{} {} {}", tag ? "member" : "line", line, reason);
    }
};
} // namespace

bool CommandSource::entity_reads_ready(const CommandQueue& commands) const {
    return settled && commands.next_admission() >= *settled &&
           commands.next_admission() - *settled == commands.size() &&
           commands.all_pending([](auto, const auto& body, auto) {
               // Recipe books hold no entities.
               return contracts::holds_alternative<contracts::CommandStorage>(body) || contracts::holds_alternative<contracts::KnowRecipes>(body);
           });
}

Words command_words(std::string_view text) {
    Words words;
    while (!text.empty()) {
        const auto start = text.find_first_not_of(' ');
        if (start == std::string_view::npos) break;
        text.remove_prefix(start);
        auto end = text.find(' ');
        // So can a selector's options.
        if (text.starts_with('@')) end = selector::length(text) == text.size() ? text.npos : selector::length(text);
        // A block argument can contain spaces, including consecutive
        // spaces inside the quoted command. Keep the source slice intact.
        if (end != text.npos) {
            const auto brace = text.substr(0, end).find('{');
            if (brace != text.npos && (programmable(text.substr(0, brace)) || editable(text.substr(0, brace)))) {
                std::size_t depth = 0;
                char quote{};
                bool escaped{};
                end = text.npos;
                for (std::size_t i = brace; i < text.size(); ++i) {
                    const char c = text[i];
                    if (escaped) escaped = false;
                    else if (quote && c == '\\') escaped = true;
                    else if (quote) { if (c == quote) quote = 0; }
                    else if (c == '\'' || c == '"') quote = c;
                    else if (c == '{') ++depth;
                    else if (c == '}' && --depth == 0) {
                        end = text.find(' ', i + 1);
                        break;
                    }
                }
            }
        }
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
    constexpr std::size_t max_listed = 32768; // one place of the queue for each block
    return box && box->volume <= max_listed && box->enqueue(queue, bundle.rules && has_player_rules(bundle.rules->id), level);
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
    auto budget = max_source_steps, modifiers = max_pack_modifiers;
    for (const auto& [name, i] : index->ids) {
        auto& program = index->programs[i];
        program.name = name;
        // Each tag is one program of calls in first-occurrence order.
        if (name.starts_with('#')) {
            program.tag = true;
            const auto* members = packs.ordered_tag("function", std::string_view(name).substr(1));
            if (!members || members->size() > max_lines) {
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
                program.steps.push_back(std::move(step));
                program.lines.push_back("function " + member);
            }
            continue;
        }
        const auto& source = sources->at(name);
        if (source.contains('\0') || !protocol::utf16_units(source)) {
            program.error = "invalid UTF-8 or embedded NUL";
            continue;
        }
        SourceLines source_lines(source);
        while (const auto next = source_lines.next()) {
            const auto line = source_lines.line;
            const auto text = *next;
            if (source_lines.open) {
                program.reject(line, "continues on a line that does not exist");
                program.forbidden = program.mistaken = true;
                break;
            }
            if (text.size() > 3 * max_line || contracts::utf16_length(text) > max_line) {
                program.reject(line, "exceeds the line limit");
                program.forbidden = program.mistaken = true;
                break;
            }
            auto words = command_words(text);
            if (words.empty() || words.front().starts_with('#')) continue;
            if (!budget || program.steps.size() == max_lines) {
                program.reject(line, "exceeds the source instruction limit");
                break;
            }
            --budget;
            if (words.front().starts_with('$') && bundle.rules && bundle.rules->id == portal_rules) {
                auto raw = text.substr(words.front().data() - text.data());
                auto compiled = function_macro::compile(raw);
                if (!compiled || compiled->slots.size() > modifiers) {
                    program.forbidden = program.mistaken = !compiled;
                    program.reject(line, "invalid macro parameters or source budget");
                    break;
                }
                modifiers -= compiled->slots.size();
                Step step;
                step.action = std::make_shared<function_macro::Line>(std::move(*compiled));
                program.macro = true;
                program.steps.push_back(std::move(step));
                program.lines.emplace_back(raw);
                continue;
            }
            if (overlong_message(text, words)) {
                program.reject(line, "has more than 256 characters to say");
                program.forbidden = program.mistaken = true;
                break;
            }
            auto step = parse_step(text, words, bundle, index->ids, index->models, &packs, components);
            if (!step) {
                // A function file cannot call the level-three tracer. Such
                // a file is absent even to an operator asking to trace it.
                // So is one with a line that is no command, or with a test
                // of a function and nothing to run after it.
                program.mistaken = view::unknown_command(bundle, text) || step.error() == "malformed data mutation";
                program.forbidden = program.mistaken || (words.size() >= 2 && words[0] == "debug" && words[1] == "function") ||
                    (words.size() >= 4 && words[0] == "execute" && words[words.size() - 2] == "function" &&
                     (words[words.size() - 3] == "if" || words[words.size() - 3] == "unless"));
                program.reject(line, step.error());
                break;
            }
            if (step->modifiers.size() > modifiers) {
                program.reject(line, "exceeds the source modifier limit");
                break;
            }
            modifiers -= step->modifiers.size();
            program.steps.push_back(std::move(*step));
            program.lines.emplace_back(text);
        }
    }
    // A function with an error does not exist for the tags either: it takes
    // the tags that require it with it.
    for (const auto& [name, i] : index->ids) {
        auto& program = index->programs[i];
        if (!program.tag || !program.error.empty()) continue;
        for (const auto& step : program.steps) {
            const auto& member = index->programs[std::get<std::size_t>(step.action)];
            if (!member.forbidden || packs.optional_call(std::string_view(name).substr(1), member.name)) continue;
            program.error = std::format("requires {}, which holds an error", member.name);
            program.forbidden = true;
            program.steps.clear();
            program.lines.clear();
            break;
        }
    }
    for (const auto& [name, i] : index->ids) {
        auto& program = index->programs[i];
        if (!program.error.empty())
            index->notes.push_back(std::format("{} {} disabled ({})", program.mistaken ? "broken function" : "function", name, program.error));
        else if (program.tag) ++index->tags;
        else ++index->available;
    }
    Functions result;
    result.index_ = std::move(index);
    return result;
}

bool Functions::known(std::string_view name) const {
    if (!index_) return false;
    const auto found = index_->ids.find(std::string(name));
    return found != index_->ids.end() && !index_->programs[found->second].forbidden;
}

std::size_t Functions::size() const noexcept { return index_ ? index_->available : 0; }
const std::vector<std::string>* Functions::lines(std::string_view name) const {
    if (!index_) return nullptr;
    const auto found = index_->ids.find(std::string(name));
    if (found == index_->ids.end()) return nullptr;
    const auto& program = index_->programs[found->second];
    return program.error.empty() ? &program.lines : nullptr;
}

std::vector<CommandReport::Call::Member> Functions::members(std::string_view name) const {
    std::vector<CommandReport::Call::Member> result;
    const auto add = [&](const Program& program) {
        if (!program.error.empty() || program.macro) return false;
        result.push_back({program.name, &program.lines});
        return true;
    };
    const auto found = index_ ? index_->ids.find(std::string(name)) : Ids::const_iterator{};
    if (!index_ || found == index_->ids.end()) return {};
    const auto& program = index_->programs[found->second];
    if (!program.tag) (void)add(program);
    else
        for (const auto& step : program.steps)
            if (!add(index_->programs[std::get<std::size_t>(step.action)])) return {};
    return result;
}

std::size_t Functions::tag_count() const noexcept { return index_ ? index_->tags : 0; }

std::span<const std::string> Functions::notes() const noexcept {
    if (!index_) return {};
    return index_->notes;
}

namespace {
// A held or deferred batch can leave the queue empty while the read engine
// still exposes the previous tick. Require an unbroken run of pending IDs.
// Small movements, clocks, scores, boss bars and the border cannot have changed any blocks.
bool readable(const CommandSource& source, const CommandQueue& queue) {
    if (!source.settled || queue.next_admission() < *source.settled ||
        queue.next_admission() - *source.settled != queue.size() || queue.size() > 128) return false;
    if (!queue.size()) return true;
    auto pending = queue;
    for (const auto& command : pending.drain()) {
        const auto& body = command.body;
        if (!contracts::holds_alternative<PlayerMove>(body) && !contracts::holds_alternative<PlayerSneak>(body) &&
            !contracts::holds_alternative<PlayerResume>(body) && !contracts::holds_alternative<SetDayTime>(body) &&
            !contracts::holds_alternative<SetWeather>(body) && !contracts::holds_alternative<SetGameRule>(body) &&
            !contracts::holds_alternative<SetDifficulty>(body) && !contracts::holds_alternative<CommandStorage>(body) &&
            !contracts::holds_alternative<ScoreMutation>(body) && !contracts::holds_alternative<BossMutation>(body) &&
            !contracts::holds_alternative<WorldBorderChange>(body) &&
            !contracts::holds_alternative<KnowRecipes>(body)) return false;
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

// A property that the block lacks matches nothing.
std::optional<bool> matches(const CommandSource& source, gameplay::BlockState actual, const BlockArgument& pattern) {
    const auto* mapping = evidence::ContentMapping::for_game_version(source.bundle.schema.content_release);
    if (!mapping) return {};
    const auto state = evidence::parse_state(mapping->notation(actual));
    if (!state) return {};
    return std::ranges::binary_search(pattern.blocks, state->id) && std::ranges::all_of(pattern.properties, [&](const auto& pair) {
        return std::ranges::find(state->properties, pair) != state->properties.end();
    });
}

// Read exactly the addressed block. A paired chest is two separate
// inventories here. Never project a combined menu or decode opaque NBT.
std::expected<gameplay::BlockEntity, CommandSource::ItemError>
container(const runtime::Engine& engine, DimensionId dimension, BlockPos pos, bool destination = false) {
    using Error = CommandSource::ItemError;
    const auto state = engine.block(dimension, pos);
    if (!state) {
        if (state.error() == ErrorCode::unloaded_chunk) return std::unexpected(Error{"argument.pos.unloaded"});
        return std::unexpected(Error{});
    }
    if (gameplay::is_decorated_pot(*state)) {
        auto box = engine.block_entity(dimension, pos);
        if (box && *box && (*box)->pot_sherds && (*box)->valid_pot()) return std::move(**box);
    }
    if (gameplay::jukebox_record(*state)) {
        auto box = engine.block_entity(dimension, pos);
        if (box && *box && gameplay::jukebox_matches(*state, **box))
            return std::move(**box);
    }
    const auto size = gameplay::container_size(state->type());
    if (!size) return std::unexpected(Error{destination ? "commands.item.target.not_a_container" :
                                                       "commands.item.source.not_a_container", {}, {}, false, pos});
    // What /item does to the closed slots of a crafter is open.
    if (destination && state->is(gameplay::BlockType::crafter)) return std::unexpected(Error{});
    auto entry = engine.block_entity(dimension, pos);
    if (!entry || !*entry || (*entry)->kind != state->type() || (*entry)->slots.size() != size)
        return std::unexpected(Error{});
    return std::move(**entry);
}

// The sequences that seedless containers advanced so far in one command.
using Revealed = std::map<std::string, gameplay::RandomSequence>;

// Fill a sealed container as its first use will. False without its table.
bool reveal(const CommandSource& source, gameplay::BlockEntity& box, Revealed& revealed) {
    using namespace gameplay;
    const auto* data = source.inventory_data;
    if (!box.valid_loot() || !can_open_loot(data, box.loot)) return false;
    if (box.loot.seed) {
        box.slots = detail::bonus_contents(data, box.loot, box.slots.size());
        return true;
    }
    const auto key = detail::shared_sequence(data, box.loot);
    if (key.empty()) return false; // the level's own stream is not readable here
    const auto known = revealed.find(key);
    RewardRandom draws;
    draws.named = known != revealed.end() ? known->second : source.engine.random_sequence(key, sequence_id_hash(key));
    if (!draws.named) return false;
    box.slots = detail::reward_contents(data, box.loot, box.slots.size(), draws);
    revealed.insert_or_assign(key, *draws.named);
    return true;
}

// An absent result, a failed command and a successful zero are distinct.
// A pending placement supplies its own callbacks at commit.
struct FunctionExit {
    bool success;
    std::int32_t value;
    std::size_t pending{}; // one-based placement receipt
    bool failed_call{};
};
struct Branch {
    std::size_t receipt;
    StoreWhen open;
};
struct Invocation {
    std::optional<FunctionExit> answer{};
    std::size_t stores{};
    const Invocation* parent{};
    bool needs_value{};
    std::optional<Branch> branch{};
    bool placements_only{};
    bool grants_only{};
};

struct Frame {
    BlockPos origin;
    unsigned uncertain{};
    bool positioned{};
    const CommandPlayer* actor{};
    DimensionId level{DimensionId::overworld};
    std::optional<Vec3> exact{};
    std::optional<Angles> rotation{};
    bool eyes{};
    std::size_t stores{}; // One-based index into the invocation's bound targets.
    // "as" and "on" change the executor independently of the location,
    // dimension and rotation used by later selectors and commands.
    std::optional<EntityTarget> entity{};
    std::optional<float> eye{};
    // This link lives only on the synchronous, depth-limited call stack.
    Invocation* invocation{};
    bool forwarding{};

    bool capturing() const noexcept { return stores || forwarding; }
};

struct StoreTargets {
    std::size_t prior;
    bool success;
    std::vector<ScoreKey> keys;
    const StoreStorage* storage{};
    std::optional<std::pair<DimensionId, StoreBlock>> block{};
    const StoreEntity* entity{};
    EntityTarget body{}; // of `entity`
};
} // namespace

struct Suspension {
    std::shared_ptr<const Step> step; // also owns what the targets point to
    std::string called;
    std::size_t next{};
    std::vector<Frame> sources; // without an executor
    std::vector<StoreTargets> stored;
    std::size_t bound_keys{};
};

namespace {
// The plan owns all pending changes. It never edits the engine while
// evaluating a condition, or consults the live simulation for a prefix.
struct Plan {
    const CommandSource& source;
    const CommandQueue& queue;
    const std::vector<Program>& programs;
    const Ids& ids;
    const Templates& models;
    std::int32_t fill_limit;
    std::int64_t day_time;
    std::size_t step_limit, visits{};
    CommandSource::Chain* chain{}; // see CommandSource
    bool cut{};                    // at the end of the chain
    bool pay() {
        if (!chain) return true;
        if (!chain->left) return !(cut = true);
        --chain->left;
        return true;
    }
    std::optional<std::size_t> fork_limit{};
    CommandReport report{};
    const Invocation* root_invocation{};
    std::optional<bool> block_result{};
    // Each branch carries its destination through preflight, even if
    // another branch writes the same coordinates in a different world.
    using Region = std::pair<DimensionId, Box>;
    using Template = std::pair<DimensionId, std::vector<SetBlock>>;
    struct Deferred {
        DimensionId level;
        std::size_t receipt;
    };
    using Opening = std::pair<DimensionId, ResolveLoot>;
    using Spawn = std::pair<DimensionId, std::shared_ptr<const CommandBody>>;
    using BlockEdit = std::pair<DimensionId, ChangeBlockData>;
    std::map<std::pair<DimensionId, BlockPos>, CommandRecord> changed_programs{};
    std::map<std::pair<DimensionId, BlockPos>, std::int32_t> changed_outputs{};
    std::size_t block_data_writes{};
    std::vector<std::variant<Region, SetDayTime, SetWeather, Template, ScoreMutation, CommandStorage, Deferred, Opening, Spawn, BlockEdit>> changes{};
    std::map<std::pair<DimensionId, BlockPos>, std::vector<ItemStack>> opened{};
    Revealed revealed{};

    void project_opening(gameplay::BlockEntity& box, DimensionId level, BlockPos at) const {
        if (box.program) {
            const auto edit = changed_programs.find({level, at});
            if (edit != changed_programs.end()) box.program = edit->second;
        } else if (box.kind == gameplay::BlockType::comparator) {
            if (const auto edit = changed_outputs.find({level, at}); edit != changed_outputs.end()) box.signal = edit->second;
        }
        if (const auto it = opened.find({level, at}); it != opened.end()) {
            box.slots = it->second;
            box.loot = {};
        }
    }
    bool deferred_scores{}, deferred_storage{};
    std::size_t deferred_targets{};
    std::optional<Branch> pending_guard{};
    function_macro::Budget macro_budget{};
    // Pointer-keyed source caches may still refer to earlier steps.
    std::deque<Step> instantiated{};
    std::size_t call_depth{};
    std::optional<bool> queued_scores{}, queued_storage{};
    std::optional<bool> current{};
    bool checked_scores{};
    std::optional<Scoreboard> preview{};
    std::size_t inspected{}, score_writes{}, inventory_work{};
    // Resolve holders at their own modifier, before any later as/at
    // changes. Forks share immutable prefixes by index.
    using Targets = StoreTargets;
    std::shared_ptr<const Step> root{}; // the command itself
    std::string_view called{}; // its last word, the name of a function
    std::vector<Targets> stored{};
    std::size_t bound_keys{}, storage_writes{};
    // Reuse a compiled condition only until the next storage assignment.
    std::map<const DataTest*, int> storage_counts{};
    std::size_t data_reads{};
    StructureSearch structures{};
    std::size_t target_budget{max_source_modifiers};
    std::optional<bool> entities_ready{};
    // Cache UUID lookups for a single settled plan. A group of arrows
    // from one archer needs at most one pass over its loaded dimension.
    std::map<DimensionId, std::map<entity::Uuid, EntityTarget>> origins{};
    // Cache only the last living source. A repeated 'on attacker' in a
    // settled group must not copy the same inventory on every branch.
    std::map<PlayerKey, entity::Uuid> hurt_by{};
    // Intern UUID spellings for the duration of both operands. Neither a
    // borrowed selector nor a live entity pointer enters a queued command.
    std::map<entity::Uuid, std::string> holders{};
    int last_count{};
    std::size_t area_work{};
    std::optional<int> last_area_count{};
    CommandSource::ItemError inventory_error{};

    bool authorized_actor() const {
        return source.sender.allowed && (source.block_source || caller());
    }

    struct Actors {
        const CommandPlayer* user{};
        std::vector<EntityTarget> mobs{};
        std::size_t size() const { return user ? 1 : mobs.size(); }
    };

    static bool actor_target(const Frame& frame, std::string_view token) {
        if (self_selector(token)) return frame.entity || !valid_player_selector(token, false);
        // Tags, distances and the like also match other entities.
        if ((token.starts_with("@e") || token.starts_with("@n")) && !token.contains("type=player") &&
            !token.contains("type=minecraft:player")) return true;
        if (token.starts_with('@')) return !valid_player_selector(token, true);
        return selector::loose_uuid(token).has_value();
    }

    std::uint64_t random_selections{};
    // An admitted change moved, made, removed or altered an entity, so the
    // settled world no longer answers questions about them.
    bool entities_stale{};

    // One actor, or a player and entities whose order does not matter.
    std::expected<Actors, std::string> actors(const Frame& frame, std::string_view token, bool multiple) {
        if (!authorized_actor()) return std::unexpected("An authorized execution source is required.");
        std::optional<EntityTarget> self = frame.entity;
        if (!self) {
            if (const auto* player = frame.actor ? frame.actor : caller())
                self = EntityTarget{player->dimension, {}, {player->key.hi, player->key.lo}};
            else if (self_selector(token)) return Actors{};
        }
        if (const auto uuid = selector::loose_uuid(token); uuid && *uuid != entity::Uuid{}) {
            const auto roster = source.sender.online;
            if (roster.size() > target_budget) return std::unexpected("Too many player visits.");
            target_budget -= roster.size();
            for (const auto& player : roster)
                if (player.key.hi == uuid->high && player.key.lo == uuid->low) return Actors{&player};
        }
        auto matches = search(frame, token, self);
        if (!matches) return std::unexpected(matches.error());
        if (!multiple && matches->size() > 1) return std::unexpected("Expected one entity.");
        Actors result;
        for (const auto& found : *matches) {
            if (found.id.value) {
                result.mobs.push_back(found);
                continue;
            }
            result.user = roster_player(found.uuid);
            if (!result.user) return std::unexpected("Player is no longer available.");
        }
        return result;
    }

    // Every form of an entity argument against one settled world.
    std::expected<std::vector<EntityTarget>, std::string> search(const Frame& frame, std::string_view token,
                                                                 const std::optional<EntityTarget>& self) {
        // The player who runs the command needs no settled entity list.
        const bool own = self_selector(token) && self && !self->id.value;
        if (!entities_ready) entities_ready = source.entity_reads_ready(queue);
        if (frame.uncertain || (!own && (!source.read_entity || !*entities_ready || entities_stale ||
            (!frame.exact && (!caller() || !caller()->positioned))))) {
            if (source.item_error) source.item_error->pending = (!frame.uncertain || source.moving) && !entities_stale && source.read_entity;
            return std::unexpected("A settled entity source is required.");
        }
        const auto* tables = protocol::ContentTables::for_protocol(source.bundle.protocol);
        if (!tables) return std::unexpected("Unknown entity registry.");
        if (const auto uuid = selector::loose_uuid(token)) {
            ActorSelection context{self, nullptr, &target_budget};
            auto found = match_entity_targets(uuid->text(), *tables, &source.engine, frame.level, origin(frame), false, &context);
            if (!found) return std::unexpected("Entity selector unavailable or visit limit exceeded.");
            return std::move(*found);
        }
        std::size_t end{};
        const auto parsed = selector::read(token, *tables, end);
        if (!parsed || end != token.size()) return std::unexpected("Invalid entity selector.");
        const Scoreboard* board{};
        if (!parsed->scores.empty() || !parsed->teams.empty()) {
            if (!source.scores) return std::unexpected("Scoreboard access is disabled.");
            const auto read = read_board();
            if (!read) return std::unexpected(read.error());
            board = *read;
        }
        const std::span<const CommandPlayer> players = projected_roster ?
            std::span<const CommandPlayer>(*projected_roster) : source.sender.online;
        selector::World world{*tables, source.engine, players, source.packs, board,
                              source.settled.value_or(0) * 64 + ++random_selections, source.read_player, source.read_entity};
        auto facts = parsed->predicates.empty() ? std::nullopt : predicate_world();
        if (facts)
            world.approves = [&](std::string_view id, const EntityTarget& ref, Vec3 at) -> std::optional<bool> {
                const auto it = facts->game.predicates.find(id);
                if (it == facts->game.predicates.end()) return {};
                ++facts->draw;
                return test_predicate(*it->second, *facts, ref, ref.dimension, at);
            };
        auto found = selector::match(*parsed, world, frame.level, origin(frame), self, target_budget);
        if (!found) return std::unexpected("Entity selector unavailable or visit limit exceeded.");
        return std::move(*found);
    }

    const CommandPlayer* roster_player(entity::Uuid uuid) const {
        const std::span<const CommandPlayer> players = projected_roster ?
            std::span<const CommandPlayer>(*projected_roster) : source.sender.online;
        const auto found = std::ranges::find(players, PlayerKey{uuid.high, uuid.low}, &CommandPlayer::key);
        return found == players.end() ? nullptr : &*found;
    }

    std::expected<std::vector<EntityTarget>, std::string> actor_group(const Frame& frame, std::string_view token) {
        // The executing entity is known, whatever earlier branches changed.
        if (token == "@s" && frame.entity && authorized_actor()) return std::vector<EntityTarget>{*frame.entity};
        if (!self_selector(token) && !selector::loose_uuid(token)) return authorized_actor() ? search(frame, token, frame.entity)
            : std::unexpected(std::string("An authorized execution source is required."));
        auto selected = actors(frame, token, true);
        if (!selected) return std::unexpected(selected.error());
        if (const auto* player = selected->user)
            return std::vector<EntityTarget>{{player->dimension, {}, {player->key.hi, player->key.lo}}};
        return std::move(selected->mobs);
    }
    ScoreSource::Holders actor_holders(const Frame& frame, std::string_view token, bool multiple) {
        if (!actor_target(frame, token)) return {};
        std::vector<std::string_view> names;
        const auto remember = [&](entity::Uuid uuid) {
            auto [it, fresh] = holders.try_emplace(uuid);
            if (fresh) it->second = uuid.text();
            names.push_back(it->second);
        };
        // A bound identity remains valid for plain @s after a staged
        // block write. A new search or filtered @s still needs a snapshot.
        if (frame.entity && token == "@s") {
            remember(frame.entity->uuid);
            return names;
        }
        const auto selected = actor_group(frame, token);
        if (!selected || selected->size() > max_score_targets || (!multiple && selected->size() > 1)) return names;
        for (const auto& target : *selected) {
            if (target.uuid == entity::Uuid{}) return std::vector<std::string_view>{};
            if (target.id.value) remember(target.uuid);
            else if (const auto* player = roster_player(target.uuid)) names.push_back(player->name);
            else return std::vector<std::string_view>{};
        }
        return names;
    }

    ScoreSource::Resolver resolver(const Frame& frame) {
        return [this, &frame](std::string_view token, bool multiple) {
            return actor_holders(frame, token, multiple);
        };
    }

    ScoreSource selection(const Frame& frame, std::string_view text = {}) {
        auto context = source.sender;
        if (projected_roster) context.online = *projected_roster;
        context.protocol = source.bundle.protocol;
        context.scores = nullptr;
        if (source.scores && (text.contains("scores={") || text.contains("team=") || text.contains(" * ") || text.ends_with(" *"))) {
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
        else if ((frame.actor || frame.entity) && !context.origin && context.allow_position) {
            const auto caller = std::ranges::find(context.online, source.sender.player, &CommandPlayer::name);
            if (caller == context.online.end() || !caller->positioned) context.allow_position = false;
            else context.origin = caller->position;
        }
        return context;
    }

    std::expected<const CommandPlayer*, std::string_view> target(const Frame& frame, std::string_view token,
                                                                 bool existence) {
        if (!authorized_actor()) return std::unexpected("An authorized player in the source dimension is required.");
        if (frame.entity && self_selector(token)) return std::unexpected("The executor is not a player.");
        const auto context = selection(frame, token);
        if (source.block_source && context.player.empty()) {
            if (!token.starts_with('@')) return command_player_named(token, context.online);
            if (self_selector(token)) return nullptr;
            auto players = match_player_selector(token, {}, context.online, existence, context.allow_position,
                                                 context.origin, context.scores, SelectorReadiness::settled, frame.level);
            if (!players) return std::unexpected(players.error());
            return players->empty() ? nullptr : players->front();
        }
        return execution_player(token, context.player, context.online, existence, context.allow_position,
                                context.origin, context.scores, frame.level);
    }

    using Reply = CommandReport::Reply;

    bool placement_pending(bool storage) {
        if (storage ? deferred_storage || source.pending_placement_storage :
                      deferred_scores || source.pending_placement_scores) return true;
        auto& pending = storage ? queued_storage : queued_scores;
        if (!pending)
            pending = !queue.all_pending([storage](auto, const CommandBody& body, auto) {
                const auto* placement = contracts::get_if<StoredPlacement>(&body);
                return !placement || std::ranges::none_of(placement->stores, [storage](const StoreDestination& dest) {
                    return storage ? std::holds_alternative<StorePath>(dest.target)
                                   : std::holds_alternative<std::vector<ScoreKey>>(dest.target);
                });
            });
        return *pending;
    }

    std::expected<const Scoreboard*, std::string> read_board(bool objectives_only = false) {
        // Deferred placements can change values but never objectives.
        if (!objectives_only && placement_pending(false))
            return std::unexpected("Placement results are pending. Retry after publication.");
        if (!checked_scores) {
            if (source.pending_scores || !queue.all_pending([](auto, const CommandBody& body, auto) {
                    return !contracts::holds_alternative<ScoreMutation>(body);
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

    // Commands before this one are not in the world yet. A player's line can
    // go behind them: the world runs it itself.
    std::unexpected<std::string> blocks_pending() {
        if (source.item_error && !source.live) source.item_error->live = true;
        return std::unexpected<std::string>("Block changes may be pending. Retry after a complete tick.");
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
            if (!*current || report.writes != slot_writes + block_data_writes)
                return blocks_pending();
            // Bound copies as well as comparisons, including a single slot
            // read repeated by a fork. The largest supported block has 27 slots.
            constexpr auto work = gameplay::container_size(gameplay::BlockType::chest);
            if (work > max_source_modifiers - inventory_work)
                return std::unexpected("Too many inventory checks.");
            inventory_work += work;
            auto at = frame.origin;
            if ((frame.uncertain & pos.relative_axes()) || !resolve(pos, frame, at))
                return std::unexpected("Inventory position is unavailable.");
            auto box = container(source.engine, frame.level, at);
            if (!box) {
                inventory_error = box.error();
                return std::unexpected("Block inventory is unavailable.");
            }
            // Stage the inspection even when the item test fails. An
            // invalid invocation discards the entire private projection.
            project_opening(*box, frame.level, at);
            if (std::cmp_less(test.range.first, box->slots.size())) {
                if (box->loot) {
                    if (!reveal(source, *box, revealed))
                        return std::unexpected("The sealed inventory needs its loot table.");
                    opened.emplace(std::pair{frame.level, at}, box->slots);
                    changes.emplace_back(Opening{frame.level, ResolveLoot{at, box->loot.seed}});
                    ++report.admissions;
                }
            }
            int total{};
            for (int i = test.range.first; i <= test.range.last && std::cmp_less(i, box->slots.size()); ++i) {
                const auto& stack = box->slots[i];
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
            if (deferred_grants.contains(player.key)) return std::unexpected("Pending loot changes.");
            const auto found = player_inventories.find(player.key);
            const auto value = found == player_inventories.end() ? source.inspect(player.key, test.range, *matcher)
                : test.range.count(found->second, found->second.avatar->held, *matcher);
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
        if (test.token.starts_with('@') && (!valid_player_selector(test.token, true) || (frame.entity && self_selector(test.token)))) {
            const auto chosen = everyone(frame, test.token);
            if (!chosen) return std::unexpected(chosen.error());
            if (chosen->empty()) return missing();
            const auto width = static_cast<std::size_t>(test.range.last - test.range.first + 2);
            for (const auto& who : *chosen) {
                if (!who.id.value) {
                    const auto* player = roster_player(who.uuid);
                    if (!player) return missing();
                    if (auto ok = inspect(*player); !ok) return std::unexpected(std::move(ok.error()));
                    continue;
                }
                if (width > max_source_modifiers - inventory_work) return std::unexpected("Too many inventory checks.");
                inventory_work += width;
                const auto body = source.engine.entity(who.dimension, who.id);
                if (!body || body->uuid != who.uuid) return missing();
                const auto add = [&](int slot) {
                    if (const auto stack = gameplay::actor_item(*body, slot); stack && matcher->matches(*stack)) total += stack->count;
                };
                for (int slot = test.range.first; slot <= test.range.last; ++slot) add(slot);
                if (test.range.extra && test.range.first == 100 && test.range.last == 103) add(105);
            }
            return total;
        }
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

    std::expected<int, std::string> count_entities(const EntityTest& test, const Frame& frame) {
        if (!authorized_actor()) return std::unexpected("An authorized player in the source dimension is required.");
        if (test.actor && actor_target(frame, test.token)) {
            const auto result = actor_group(frame, test.token);
            if (!result) return std::unexpected(result.error());
            return static_cast<int>(result->size());
        }
        if (source.sender.online.size() > target_budget) return std::unexpected("Too many player visits.");
        target_budget -= source.sender.online.size();
        if (!test.token.starts_with('@')) {
            if (command_player_named(test.token, source.sender.online)) return 1;
            // The live entity reader supplies a complete connected roster.
            // A restricted command host cannot assert a name is absent.
            if (source.read_entity) return 0;
            return std::unexpected("Unknown execution player.");
        }
        const auto matches = selection_group(frame, test.token, SelectorReadiness::settled);
        if (!matches) return std::unexpected(std::string(matches.error()));
        return static_cast<int>(matches->size());
    }

    std::expected<protocol::nbt::Tag, std::string> read_root(const DataTest& test, const Position& pos,
                                                          const Frame& frame, DataAnswer* answer) {
        using Kind = DataTest::Kind;
        if (!authorized_actor()) return std::unexpected("An authorized data source is required.");
        if (test.kind == Kind::storage) {
            if (!source.read_storage) return std::unexpected("An authorized command storage source is required.");
            if (placement_pending(true))
                return std::unexpected("Placement results are pending. Retry after publication.");
            report.reads_storage = true;
            if (answer) answer->subject = test.id;
        }
        // Bound root projections as well as repeated entity and array scans.
        if (data_reads == 64) return std::unexpected("Data condition read limit exceeded.");
        ++data_reads;
        const auto field = test.path.empty() ? std::string_view{} : std::string_view(test.path.front().key);
        if (answer) answer->field = field;
        const auto missing = [&](std::string_view key) {
            inventory_error.key = key;
            return std::unexpected("Data source is unavailable.");
        };
        CommandSource::DataField root;
        if (test.kind == Kind::storage) {
            root = source.read_storage(test.id);
        } else if (test.kind == Kind::block) {
            if (!source.read_block) return std::unexpected("An authorized block data source is required.");
            if (!current) current = readable(source, queue);
            if (source.item_error) source.item_error->pending = !*current;
            if (!*current || report.writes != block_data_writes + slot_writes)
                return blocks_pending();
            auto at = frame.origin;
            if ((frame.uncertain & pos.relative_axes()) || !resolve(pos, frame, at))
                return std::unexpected("Data position is unavailable.");
            const auto state = source.engine.block(frame.level, at);
            if (!state && state.error() == ErrorCode::unloaded_chunk) return missing("argument.pos.unloaded");
            if (!state) return std::unexpected("Block data is unavailable.");
            auto box = source.engine.block_entity(frame.level, at);
            if (!box) return std::unexpected("Block entity is unavailable.");
            if (answer) answer->subject = at;
            if (*box) {
                if ((*box)->kind != state->type()) return std::unexpected("Inconsistent block entity.");
                project_opening(**box, frame.level, at);
                root = source.read_block(**box, *state, at, field);
                if (!root) root = source.read_block(**box, *state, at, {}); // whoever asks says what is missing
                if (root) apply_container_variant(*root, *state);
            } else {
                root = implicit_block_data(*state, at, source.bundle.protocol == 772);
                if (!root) return missing("commands.data.block.invalid");
            }
        } else {
            if (!entities_ready) entities_ready = source.entity_reads_ready(queue);
            if (source.item_error) source.item_error->pending = !*entities_ready;
            if (!*entities_ready || report.writes != slot_writes + block_data_writes)
                return std::unexpected("Entity changes may be pending. Retry after a complete tick.");
            Actors selected;
            if (actor_target(frame, test.id)) {
                auto result = actors(frame, test.id, false);
                if (!result) return std::unexpected(result.error());
                selected = std::move(*result);
            } else {
                const auto player = target(frame, test.id, false);
                if (!player && test.id.starts_with('@')) return std::unexpected(std::string(player.error()));
                if (player) selected.user = *player;
            }
            if (!selected.size()) return missing("argument.entity.notfound.entity");
            if (selected.user) {
                if (answer) answer->subject = selected.user->key;
                if (!source.read_player || field.empty()) return std::unexpected("Player data is unavailable.");
                root = source.read_player(selected.user->key, field);
                if (const auto found = player_inventories.find(selected.user->key); found != player_inventories.end()) {
                    const auto* tables = protocol::ContentTables::for_protocol(source.bundle.protocol);
                    if (!root || !tables || !source.summon_wire) return std::unexpected("Player data is unavailable.");
                    root = view::player_data_source(found->second, found->second.avatar->held, true, field,
                                                    *tables, *source.summon_wire);
                }
            } else {
                const auto& ref = selected.mobs.front();
                const auto actor = source.engine.entity(ref.dimension, ref.id);
                if (!actor || actor->uuid != ref.uuid) return std::unexpected("Entity identity changed.");
                if (answer) answer->subject = ref;
                root = source.read_entity(*actor, field);
            }
        }
        if (!root || root->type() != protocol::nbt::TagType::compound)
            return std::unexpected("Data field is unavailable.");
        return std::move(*root);
    }

    std::expected<int, std::string> count_data(const DataTest& test, const Position& pos, const Frame& frame) {
        using Kind = DataTest::Kind;
        if (test.kind == Kind::storage)
            if (const auto seen = storage_counts.find(&test); seen != storage_counts.end()) return seen->second;
        auto root = read_root(test, pos, frame, nullptr);
        if (!root) return std::unexpected(root.error());
        auto values = nbt_path::select(std::move(*root), test.path);
        if (!values && !values.error()) return std::unexpected("Data condition result limit exceeded.");
        const auto count = values ? static_cast<int>(values->size()) : 0;
        if (test.kind == Kind::storage) storage_counts.emplace(&test, count);
        return count;
    }

    std::expected<bool, std::string> same_block_data(DimensionId level, gameplay::BlockType kind,
                                                    BlockPos from, BlockPos to) const {
        auto a = source.engine.block_entity(level, from);
        auto b = source.engine.block_entity(level, to);
        if (!a || !b) return std::unexpected("Block entity is unavailable.");
        if (!*a && !*b && !gameplay::container_size(kind)) return true;
        if (!*a || !*b || (*a)->kind != kind || (*b)->kind != kind || !source.read_block)
            return std::unexpected("Inconsistent or unavailable block entity.");
        // Project complete inventories at the same origin. Positions,
        // viewer lists and creation order have no bearing on equality.
        project_opening(**a, level, from);
        project_opening(**b, level, to);
        const auto here = source.engine.block(level, from), there = source.engine.block(level, to);
        if (!here || !there) return std::unexpected("Block entity is unavailable.");
        const auto left = source.read_block(**a, *here, {}, (*a)->loot ? "LootTable" : "Items");
        const auto right = source.read_block(**b, *there, {}, (*b)->loot ? "LootTable" : "Items");
        if (!left || !right) return std::unexpected("Block entity comparison is unsupported.");
        return protocol::nbt::canonical(*left) == protocol::nbt::canonical(*right);
    }

    // A mismatch has no count. An entirely masked region matches with
    // count zero. Unavailable data can authorize neither branch.
    std::expected<std::optional<int>, std::string>
    compare_area(const Position& first, const AreaTest& area, const Frame& frame) {
        constexpr int limit = 32768;
        if (frame.uncertain & (first.relative_axes() | area.end.relative_axes() | area.destination.relative_axes()))
            return std::unexpected("Wait for the player's accepted position.");
        auto a = frame.origin, b = a, dest = a;
        if (!resolve(first, frame, a) || !resolve(area.end, frame, b) || !resolve(area.destination, frame, dest)) {
            inventory_error.key = "argument.pos.outofworld";
            return std::unexpected("Invalid comparison position.");
        }
        const BlockPos low{std::min(a.x, b.x), std::min(a.y, b.y), std::min(a.z, b.z)};
        const BlockPos span{std::max(a.x, b.x) - low.x, std::max(a.y, b.y) - low.y, std::max(a.z, b.z) - low.z};
        const auto volume = std::int64_t{span.x + 1} * (span.z + 1) * (span.y + 1);
        if (volume > limit) {
            if (std::in_range<int>(volume)) {
                inventory_error.key = "commands.execute.blocks.toobig";
                inventory_error.limit = {limit, static_cast<int>(volume)};
            }
            return std::unexpected("Too many blocks to compare.");
        }
        const BlockPos far{dest.x + span.x, dest.y + span.y, dest.z + span.z};
        if (!within_border(far) || !source.bundle.shape(frame.level).contains_y(far.y)) {
            inventory_error.key = "argument.pos.outofworld";
            return std::unexpected("Comparison destination crosses the world limits.");
        }
        if (std::cmp_greater(volume, max_source_modifiers - area_work))
            return std::unexpected("Block comparison work limit exceeded.");
        area_work += static_cast<std::size_t>(volume);
        int matched{};
        bool equal = true;
        // Check both footprints even after a mismatch. No absent column
        // or unprojectable inventory may turn into a successful 'unless'.
        for (int z = 0; z <= span.z; ++z) {
            for (int y = 0; y <= span.y; ++y) {
                for (int x = 0; x <= span.x; ++x) {
                    const BlockPos from{low.x + x, low.y + y, low.z + z};
                    const BlockPos to{dest.x + x, dest.y + y, dest.z + z};
                    const auto left = source.engine.block(frame.level, from);
                    const auto right = source.engine.block(frame.level, to);
                    if ((!left && left.error() == ErrorCode::unloaded_chunk) ||
                        (!right && right.error() == ErrorCode::unloaded_chunk))
                        inventory_error.key = "argument.pos.unloaded";
                    if (!left || !right || left->is_unloaded() || right->is_unloaded())
                        return std::unexpected("Block comparison requires two loaded regions.");
                    if (area.masked && left->is_air()) continue;
                    ++matched;
                    if (*left != *right) {
                        equal = false;
                    } else if (!left->is_air()) {
                        const auto data = same_block_data(frame.level, left->type(), from, to);
                        if (!data) return std::unexpected(data.error());
                        equal &= *data;
                    }
                }
            }
        }
        if (!equal) return std::nullopt;
        return matched;
    }

    // What a predicate reads of the settled world.
    std::optional<PredicateWorld> predicate_world() {
        if (!source.packs || !source.inventory_data || !source.summon_wire || !source.read_entity) return {};
        const Scoreboard* board{};
        if (source.scores) if (const auto read = read_board()) board = *read;
        PredicateWorld world{.bundle = source.bundle, .engine = source.engine, .packs = *source.packs, .game = *source.inventory_data,
                             .wire = *source.summon_wire};
        world.players = projected_roster ? std::span<const CommandPlayer>(*projected_roster) : source.sender.online;
        world.scores = board;
        world.read_player = source.read_player;
        world.read_entity = source.read_entity;
        world.read_block = source.read_block;
        if (source.read_storage) world.read_storage = [this](std::string_view id) { return source.read_storage(id).value_or(Tag::compound()); };
        world.day_time = day_time;
        world.draw = source.settled.value_or(0) * 64 + ++random_selections;
        return world;
    }

    std::expected<bool, std::string> ask(const PredicateTest& asked, const Frame& frame) {
        const auto world = predicate_world();
        if (!world) return std::unexpected("Predicates need an authorized source.");
        std::shared_ptr<const gameplay::RewardPredicate> program;
        if (asked.own) {
            auto built = compile_predicate(*asked.own, world->game, world->packs, *protocol::ContentTables::for_protocol(source.bundle.protocol),
                                           *protocol::ComponentCodec::for_protocol(source.bundle.schema.component_schema),
                                           source.summon_wire->component_context());
            if (!built) return std::unexpected("Circuit cannot run this predicate: " + built.error());
            program = std::move(*built);
        } else if (const auto it = world->game.predicates.find(asked.id); it != world->game.predicates.end()) program = it->second;
        else return std::unexpected("Circuit cannot run this predicate.");
        if (!current) current = readable(source, queue);
        if (!*current || report.writes) return blocks_pending();
        if (frame.uncertain) return std::unexpected("Wait for the player's accepted position.");
        auto self = frame.entity;
        if (!self)
            if (const auto* player = frame.actor ? frame.actor : caller()) self = EntityTarget{player->dimension, {}, {player->key.hi, player->key.lo}};
        const auto hit = test_predicate(*program, *world, self, frame.level, origin(frame));
        if (!hit) return std::unexpected("This predicate has no answer here.");
        return *hit;
    }

    std::expected<bool, std::string> test(const Condition& guard, const Frame& frame) {
        if (const auto* predicate = std::get_if<PredicateTest>(&guard.target)) {
            if (!source.packs || source.packs->fingerprint() != source.fingerprint)
                return std::unexpected("Predicate data does not match the active world.");
            const auto hit = ask(*predicate, frame);
            if (!hit) return std::unexpected(hit.error());
            return *hit != guard.unless;
        }
        if (const auto* call = std::get_if<FunctionTest>(&guard.target)) {
            if (!source.sender.allowed) return std::unexpected("An authorized execution source is required.");
            // A missing function, a broken one and an empty tag end the line,
            // even for "unless" (tests/fixtures/commands/talk_calls-*.txt). An
            // existing function with no return instead tests false.
            if (call->id >= programs.size() || !programs[call->id].error.empty()) return false;
            const auto& program = programs[call->id];
            if (program.tag && program.steps.empty()) return false;
            if (!pay()) return false;
            auto value = invoke(program, frame, true, false);
            if (!value) return std::unexpected(value.error());
            if (cut) return false;
            if (*value && (**value).pending) {
                const auto receipt = (**value).pending;
                if (report.placements.at(receipt - 1).function.conditional)
                    return std::unexpected("Nested conditional placement results require publication.");
                pending_guard = Branch{receipt, guard.unless ? StoreWhen::unchanged : StoreWhen::changed};
                return true;
            }
            return bool(*value && (**value).value) != guard.unless;
        }
        if (const auto* data = std::get_if<DataTest>(&guard.target)) {
            auto count = count_data(*data, guard.pos, frame);
            if (!count) return std::unexpected(std::move(count.error()));
            last_count = *count;
            return (*count != 0) != guard.unless;
        }
        if (const auto* items = std::get_if<InventoryTest>(&guard.target)) {
            auto count = count_items(*items, guard.pos, frame);
            if (!count) return std::unexpected(std::move(count.error()));
            last_count = *count;
            return (*count != 0) != guard.unless;
        }
        if (const auto* level = std::get_if<DimensionId>(&guard.target)) return (*level == frame.level) != guard.unless;
        if (const auto* entity = std::get_if<EntityTest>(&guard.target)) {
            const auto count = count_entities(*entity, frame);
            if (!count) return std::unexpected(count.error());
            last_count = *count;
            return (*count != 0) != guard.unless;
        }
        if (const auto* score = std::get_if<ScoreCondition>(&guard.target)) {
            if (!source.scores || !source.sender.allowed) return std::unexpected("Scoreboard access is disabled.");
            const auto board = read_board();
            if (!board) return std::unexpected(board.error());
            const auto entities = resolver(frame);
            auto sender = selection(frame);
            sender.entities = &entities;
            sender.scores = *board;
            const auto result = score->evaluate(**board, sender);
            if (!result) return std::unexpected(result.error());
            return *result != guard.unless;
        }
        if (!current) current = readable(source, queue);
        if (!*current || report.writes)
            return blocks_pending();
        if (frame.uncertain & guard.pos.relative_axes()) return std::unexpected("Wait for the player's accepted position.");
        if (const auto* area = std::get_if<AreaTest>(&guard.target)) {
            const auto result = compare_area(guard.pos, *area, frame);
            if (!result) return std::unexpected(result.error());
            last_area_count = *result;
            return result->has_value() != guard.unless;
        }
        const auto* biome = std::get_if<BiomeTest>(&guard.target);
        auto at = frame.origin;
        if (!resolve(guard.pos, frame, at)) {
            if (biome) inventory_error.key = "argument.pos.outofworld";
            return std::unexpected("Invalid block test position.");
        }
        const auto actual = source.engine.block(frame.level, at);
        if (biome) {
            if (!actual || *actual == gameplay::BlockState::unloaded_sentinel()) {
                if (!actual && actual.error() == ErrorCode::unloaded_chunk)
                    inventory_error.key = "argument.pos.unloaded";
                return std::unexpected("Biome test requires a loaded position.");
            }
            // A loaded coordinate can select a quart in an adjacent
            // column. Use the world's seeded zoom, including saved cells.
            const auto id = source.engine.biome_at(frame.level, at);
            if (!BiomeTest::registered(source.bundle, id))
                return std::unexpected("Biome data is unavailable.");
            if (!biome->tag) return (id == biome->id) != guard.unless;
            if (!source.packs || source.packs->fingerprint() != source.fingerprint)
                return std::unexpected("Biome tags do not match the active world.");
            const auto* members = source.packs->tag("worldgen/biome", biome->id);
            if (!members) return std::unexpected("Unknown biome tag.");
            return std::ranges::binary_search(*members, id) != guard.unless;
        }
        // 'loaded' asks whether this published column can be read. No
        // other failure is evidence for 'unless loaded'.
        if (std::holds_alternative<std::monostate>(guard.target)) {
            if (!actual && actual.error() == ErrorCode::unloaded_chunk) return guard.unless;
            if (!actual || *actual == gameplay::BlockState::unloaded_sentinel())
                return std::unexpected("Cannot determine whether this position is loaded.");
            return !guard.unless;
        }
        if (!actual || *actual == gameplay::BlockState::unloaded_sentinel()) {
            if (frame.capturing() && !actual && actual.error() == ErrorCode::unloaded_chunk)
                inventory_error.key = "argument.pos.unloaded";
            return std::unexpected("Block test requires a loaded position.");
        }
        if (const auto* pattern = std::get_if<std::shared_ptr<const BlockArgument>>(&guard.target)) {
            auto hit = matches(source, *actual, **pattern);
            if (!hit) return std::unexpected("Block test requires a known state.");
            if (*hit && (*pattern)->data) {
                const auto box = source.engine.block_entity(frame.level, at);
                if (!box) return std::unexpected("Block contents are unavailable.");
                if (*box) {
                    if (!source.read_block) return std::unexpected("An authorized block data source is required.");
                    const auto root = source.read_block(**box, *actual, at, {});
                    if (!root) return std::unexpected("Block contents are unavailable.");
                    hit = nbt_path::matches(*root, *(*pattern)->data);
                } else {
                    const auto root = implicit_block_data(*actual, at, source.bundle.protocol == 772);
                    hit = root && nbt_path::matches(*root, *(*pattern)->data);
                }
            }
            return *hit != guard.unless;
        }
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
        if (!*current) return blocks_pending();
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
        if (const auto* start = source.start) {
            Frame frame{.origin = block_of(start->at), .level = start->level, .exact = start->at, .rotation = start->rotation,
                        .eyes = start->eyes};
            if (start->executor && !start->executor->id.value) frame.actor = roster_player(start->executor->uuid);
            else frame.entity = start->executor;
            return frame;
        }
        if (source.block_source)
            return {.origin = source.origin, .level = source.level, .exact = source.sender.origin,
                    .rotation = Angles{source.vehicle_yaw, 0.f}, .entity = source.vehicle};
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
        if (frame.eyes && frame.entity) {
            if (!frame.eye) return {};
            point.y += *frame.eye;
        } else if (frame.eyes) return eyes(point, frame.actor ? frame.actor : caller());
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

    std::expected<void, std::string> bind_location(Frame& frame, ExecutionPlayer::Mode mode, Vec3 pos,
                                                    DimensionId level, std::optional<Angles> rotation,
                                                    std::optional<Vec3> target_eye) const {
        using Mode = ExecutionPlayer::Mode;
        if (!valid_dimension(static_cast<std::uint8_t>(level))) return std::unexpected("Invalid target dimension.");
        if (mode == Mode::rotated) {
            if (!rotation) return std::unexpected("Wait for a settled rotation.");
            frame.rotation = rotation;
            return {};
        }
        // "positioned as" takes coordinates only. "at" changes world and rotation too.
        if (mode == Mode::at) {
            frame.level = level;
            frame.rotation = rotation;
        }
        const auto& shape = source.bundle.shape(level);
        if (!within_border(pos) || pos.y < shape.min_y || pos.y >= shape.min_y + shape.height)
            return std::unexpected("A settled target within the world is required.");
        if (mode == Mode::facing) {
            if (!target_eye) return std::unexpected("A settled target pose is required.");
            return face(frame, *target_eye);
        }
        frame.exact = pos;
        frame.origin = block_of(pos);
        frame.uncertain = 0;
        frame.positioned = false;
        return {};
    }

    std::expected<void, std::string> bind(Frame& frame, const CommandPlayer& player, ExecutionPlayer::Mode mode,
                                          bool target_eyes) const {
        if (mode == ExecutionPlayer::Mode::as) {
            frame.actor = &player;
            frame.entity.reset();
            frame.eye.reset();
            return {};
        }
        if (!player.positioned) return std::unexpected("A settled target within the world is required.");
        return bind_location(frame, mode, player.position, player.dimension, orientation(&player),
                             target_eyes ? eyes(player.position, &player) : std::optional(player.position));
    }

    std::expected<void, std::string> bind(Frame& frame, const EntityTarget& ref, ExecutionPlayer::Mode mode,
                                          bool target_eyes) const {
        const auto actor = source.engine.entity(ref.dimension, ref.id);
        if (!actor || actor->uuid != ref.uuid || ref.uuid == entity::Uuid{})
            return std::unexpected("Entity identity changed.");
        if (mode == ExecutionPlayer::Mode::as) {
            frame.actor = nullptr;
            frame.entity = ref;
            frame.eye = gameplay::entity_eye_height(*actor);
            return {};
        }
        auto look = actor->position;
        if (target_eyes) {
            const auto y = gameplay::entity_eye_height(*actor);
            if (!y) return std::unexpected("Unknown entity eye height.");
            look.y += *y;
        }
        std::optional<Angles> rotation;
        if (const auto angles = command_rotation(*actor); angles && angles->finite())
            rotation.emplace(angles->yaw, angles->pitch);
        return bind_location(frame, mode, actor->position, ref.dimension, rotation, look);
    }

    std::expected<std::vector<const CommandPlayer*>, std::string_view>
    selection_group(const Frame& frame, std::string_view token, SelectorReadiness readiness) {
        if (!authorized_actor()) return std::unexpected("An authorized player in the source dimension is required.");
        if (frame.entity && self_selector(token)) return std::unexpected("The executor is not a player.");
        auto context = selection(frame, token);
        if (source.block_source && context.player.empty()) {
            if (self_selector(token)) return std::vector<const CommandPlayer*>{};
            return match_player_selector(token, {}, context.online, true, context.allow_position, context.origin,
                                         context.scores, readiness, frame.level);
        }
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
        std::vector<const CommandPlayer*> players;
        std::vector<EntityTarget> actors; // players and entities in selection order
        if (actor_target(frame, fork.token)) {
            auto selected = actor_group(frame, fork.token);
            if (!selected) return std::unexpected(selected.error());
            actors = std::move(*selected);
        } else {
            auto selected = selection_group(frame, fork.token, SelectorReadiness::current);
            if (!selected) return std::unexpected(std::string(selected.error()));
            players = std::move(*selected);
        }
        if (players.empty() && actors.empty()) {
            ++report.skipped;
            return {};
        }
        if (!fork_limit) {
            const auto limit = gameplay::game_rule_value(source.bundle, source.rules, "maxCommandForkCount");
            fork_limit = std::clamp(limit, 0, static_cast<std::int32_t>(max_steps));
        }
        if (players.size() + actors.size() > *fork_limit - next.size())
            return std::unexpected("Command fork limit exceeded.");
        for (const auto& actor : actors) {
            next.push_back(frame);
            const auto* player = actor.id.value ? nullptr : roster_player(actor.uuid);
            if (!actor.id.value && !player) return std::unexpected("Player is no longer available.");
            auto ok = player ? bind(next.back(), *player, fork.mode, fork.eyes) : bind(next.back(), actor, fork.mode, fork.eyes);
            if (!ok) return ok;
        }
        for (const auto* player : players) {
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

    std::expected<bool, std::string> bind_store(const StoreScore& store, Frame& frame) {
        if (!source.scores || !source.sender.allowed || !source.score_reply_available || !source.score_reply_slots)
            return std::unexpected("Scoreboard access or reply space is unavailable.");
        const auto board = read_board(!store.target.holder().contains("scores={") && !store.target.holder().contains("team="));
        if (!board) return std::unexpected(board.error());
        const auto objective = store.target.objective();
        // Recorded: in a function such a line does nothing, and the next one runs.
        const bool line = frame.invocation != root_invocation;
        if (!(**board).objectives().contains(objective)) {
            if (line) return false;
            inventory_error.key = "arguments.objective.notFound";
            inventory_error.name = objective;
            return std::unexpected("Unknown destination objective.");
        }
        if (source.sender.online.size() > target_budget)
            return std::unexpected("Too many score holder visits.");
        target_budget -= source.sender.online.size();
        Targets targets{frame.stores, store.success, {}};
        const auto name = store.target.holder();
        if (name.starts_with('@') && actor_target(frame, name)) {
            const auto selected = actor_holders(frame, name, true);
            if (selected && selected->empty() && line) return false;
            if (!selected || selected->empty() || selected->size() > max_score_targets - bound_keys)
                return std::unexpected("Invalid or excessive entity score destinations.");
            for (const auto holder : *selected) targets.keys.emplace_back(holder, objective);
        } else if (name.starts_with('@') && name != "@s") {
            const auto selected = selection_group(frame, name, SelectorReadiness::settled);
            if (!selected) return std::unexpected(std::string(selected.error()));
            if (selected->empty()) {
                if (line) return false;
                inventory_error.key = "argument.entity.notfound.entity";
                return std::unexpected("No score targets were selected.");
            }
            if (selected->size() > max_score_targets - bound_keys)
                return std::unexpected("Score destination limit exceeded.");
            for (const auto* player : *selected) targets.keys.emplace_back(player->name, objective);
        } else {
            const auto holder = resolve_score_holder(name, selection(frame, name));
            if (!valid_score_holder(holder) || bound_keys == max_score_targets)
                return std::unexpected("Invalid or excessive score destinations.");
            targets.keys.emplace_back(holder, objective);
        }
        bound_keys += targets.keys.size();
        stored.push_back(std::move(targets));
        frame.stores = stored.size();
        return true;
    }

    std::expected<bool, std::string> mob_origin(Frame& frame, DimensionId level, entity::Uuid id) {
        auto [index, fresh] = origins.try_emplace(level);
        auto& loaded = index->second;
        if (fresh) {
            bool valid = true;
            const bool available = source.engine.visit_loaded_entities(level, [&](const gameplay::Entity& e) {
                if (!target_budget) {
                    valid = false;
                    return;
                }
                --target_budget;
                if (e.uuid != entity::Uuid{} && !loaded.emplace(e.uuid, EntityTarget{level, e.id, e.uuid}).second)
                    valid = false;
            });
            if (!available || !valid) return std::unexpected("Entity origin lookup is unavailable.");
        }
        const auto found = loaded.find(id);
        if (found == loaded.end()) return false;
        if (auto ok = bind(frame, found->second, ExecutionPlayer::Mode::as, false); !ok)
            return std::unexpected(std::move(ok.error()));
        return true;
    }

    std::expected<bool, std::string> player_attacker(Frame& frame) {
        const auto* actor = frame.actor ? frame.actor : caller();
        if (!actor) return false;
        auto [it, first] = hurt_by.try_emplace(actor->key);
        if (first) {
            const auto state = source.engine.player(actor->key);
            if (!state || !state->avatar || state->avatar->dimension != actor->dimension)
                return std::unexpected("Player attacker data is unavailable.");
            it->second = state->profile.contact.attacker;
        }
        const auto id = it->second;
        if (id == entity::Uuid{}) return false;
        const auto online = source.sender.online;
        if (online.size() > target_budget) return std::unexpected("Too many player visits.");
        target_budget -= online.size();
        const auto found = std::ranges::find(online, PlayerKey{id.high, id.low}, &CommandPlayer::key);
        if (found != online.end()) {
            if (auto ok = bind(frame, *found, ExecutionPlayer::Mode::as, false); !ok)
                return std::unexpected(std::move(ok.error()));
            return true;
        }
        // Use the victim's level even after 'execute in'. Neither the
        // projectile itself nor a newly resolved item can be a living source.
        Frame next = frame;
        auto bound = mob_origin(next, actor->dimension, id);
        if (!bound || !*bound) return bound;
        const auto mob = source.engine.entity(actor->dimension, next.entity->id);
        if (!mob || mob->uuid != id || !(mob->undead_family() || mob->has_ground_body() || mob->fish_family() ||
            gameplay::animal_species(mob->kind) || mob->kind == gameplay::EntityKind::endermite)) return false;
        frame = next;
        return true;
    }

    // Charges one lookup against a settled world.
    std::expected<void, std::string> settled_entities() {
        if (!entities_ready) entities_ready = source.entity_reads_ready(queue);
        if (source.item_error) source.item_error->pending = source.read_entity && !*entities_ready;
        if (!source.read_entity || !*entities_ready || entities_stale || !target_budget)
            return std::unexpected("A settled entity source is required.");
        --target_budget;
        return {};
    }

    // Everything that sits on an entity, the driver first.
    static std::vector<gameplay::BoatSeat> seated(const gameplay::Entity& e) {
        std::vector<gameplay::BoatSeat> out;
        if (e.is_vehicle())
            for (const auto& seat : e.vehicle_ride().read().seats) if (seat.occupied()) out.push_back(seat);
        if (gameplay::detail::mounts::rideable(e.kind))
            for (const auto& key : gameplay::detail::mounts::passengers(e)) if (key != PlayerKey{}) out.push_back({key, {}});
        if (e.uses_mob_payload() && e.mob().equipped().jockey.value) out.push_back({{}, e.mob().equipped().jockey});
        std::ranges::copy(e.aboard.read().seats, std::back_inserter(out));
        return out;
    }

    std::expected<bool, std::string> board(Frame& frame, DimensionId level, const gameplay::BoatSeat& seat) {
        if (seat.creature.value) {
            const auto rider = source.engine.entity(level, seat.creature);
            if (!rider) return std::unexpected("Execution entity changed.");
            if (auto ok = bind(frame, EntityTarget{level, rider->id, rider->uuid}, ExecutionPlayer::Mode::as, false); !ok)
                return std::unexpected(std::move(ok.error()));
            return true;
        }
        const auto* rider = roster_player({seat.player.hi, seat.player.lo});
        if (!rider) return false;
        if (auto ok = bind(frame, *rider, ExecutionPlayer::Mode::as, false); !ok) return std::unexpected(std::move(ok.error()));
        return true;
    }

    std::expected<void, std::string> passengers(const Frame& frame, std::vector<Frame>& next) {
        if (!authorized_actor()) return std::unexpected("An authorized execution source is required.");
        if (auto ok = settled_entities(); !ok) return ok;
        // Nothing can ride a player here.
        if (!frame.entity) return {};
        const auto body = source.engine.entity(frame.entity->dimension, frame.entity->id);
        if (!body || body->uuid != frame.entity->uuid) return std::unexpected("Execution entity changed.");
        for (const auto& seat : seats_of(*body)) {
            next.push_back(frame);
            const auto bound = board(next.back(), frame.entity->dimension, seat);
            if (!bound) return std::unexpected(bound.error());
            if (!*bound) next.pop_back();
        }
        return {};
    }

    std::expected<bool, std::string> carrier(Frame& frame) {
        const auto* user = frame.entity ? nullptr : frame.actor ? frame.actor : caller();
        if (!frame.entity && !user) return false;
        const auto level = user ? user->dimension : frame.entity->dimension;
        std::optional<EntityTarget> found;
        std::size_t visits{};
        const bool available = source.engine.visit_loaded_entities(level, [&](const gameplay::Entity& e) {
            ++visits;
            if (found) return;
            for (const auto& seat : seats_of(e))
                if (user ? seat.player == user->key : seat.creature == frame.entity->id) found = {level, e.id, e.uuid};
        });
        if (!available || visits > target_budget) return std::unexpected("Entity lookup is unavailable.");
        target_budget -= visits;
        if (!found) return false;
        if (auto ok = bind(frame, *found, ExecutionPlayer::Mode::as, false); !ok) return std::unexpected(std::move(ok.error()));
        return true;
    }

    std::expected<bool, std::string> surface(Frame& frame, Surface kind) {
        if (!current) current = readable(source, queue);
        if (!*current || report.writes) return blocks_pending();
        if (frame.uncertain) return std::unexpected("Wait for the player's accepted position.");
        auto p = origin(frame);
        const auto& shape = source.bundle.shape(frame.level);
        auto at = block_of(p);
        for (at.y = shape.min_y + shape.height - 1; at.y >= shape.min_y; --at.y) {
            const auto block = source.engine.block(frame.level, at);
            if (!block) {
                if (block.error() == ErrorCode::unloaded_chunk) inventory_error.key = "argument.pos.unloaded";
                return std::unexpected("Heightmap column is unavailable.");
            }
            const auto state = gameplay::registry_equivalent(*block);
            const bool stops = kind == Surface::world_surface ? !block->is_air()
                : kind == Surface::ocean_floor ? state && gameplay::registry::solid(*state)
                : kind == Surface::motion_blocking ? gameplay::motion_blocking(*block) : gameplay::motion_blocking_no_leaves(*block);
            if (stops) break;
        }
        p.y = at.y + 1;
        frame.exact = p;
        frame.origin = block_of(p);
        frame.eyes = false;
        return true;
    }

    std::expected<bool, std::string> relate(Frame& frame, Relation relation) {
        if (!authorized_actor()) return std::unexpected("An authorized execution source is required.");
        // None of the current models is a tameable companion. Pickup
        // rights and projectile origins do not satisfy "on owner".
        if (relation == Relation::owner || (!frame.entity && relation != Relation::attacker && relation != Relation::vehicle)) return false;
        if (auto ok = settled_entities(); !ok) return std::unexpected(std::move(ok.error()));
        if (relation == Relation::vehicle) return carrier(frame);
        if (!frame.entity) return player_attacker(frame);
        const auto ref = *frame.entity;
        const auto current = source.engine.entity(ref.dimension, ref.id);
        if (!current || current->uuid != ref.uuid || !current->matches_kind())
            return std::unexpected("Execution entity changed.");
        const auto& e = *current;
        using enum gameplay::EntityKind;
        PlayerKey player{};
        if (relation == Relation::controller) {
            const auto riders = seats_of(e);
            if (riders.empty() || e.kind == minecart) return false;
            return board(frame, ref.dimension, riders.front());
        }
        if (relation == Relation::leasher) {
            const auto* leash = e.leash_body() ? e.leash() : nullptr;
            if (!leash) return false;
            // The knot on a fence is no entity of its own here.
            if (leash->fence) return std::unexpected("A leash knot cannot run commands.");
            if (const auto* holder = roster_player(leash->holder)) {
                if (auto ok = bind(frame, *holder, ExecutionPlayer::Mode::as, false); !ok) return std::unexpected(std::move(ok.error()));
                return true;
            }
            return mob_origin(frame, ref.dimension, leash->holder);
        }
        if (relation == Relation::target) {
            const auto creature = e.undead_family() ? e.undead().activity.victim :
                                  e.kind == endermite ? e.endermite().activity.victim : entity::Uuid{};
            if (creature != entity::Uuid{}) return mob_origin(frame, ref.dimension, creature);
            if (e.undead_family()) player = e.undead().activity.target;
            else if (e.has_ground_body()) {
                if (e.uses_mob_payload() && e.mob().victim != entity::Uuid{})
                    return mob_origin(frame, ref.dimension, e.mob().victim);
                player = e.hostile_mob().activity.target;
            }
            else if (e.kind == endermite) player = e.endermite().activity.target;
        } else if (relation == Relation::attacker) {
            // The last living attacker survives one turn longer than
            // experience credit. A credit timer alone cannot identify it.
            const auto source_hit = e.animal_attacker();
            if (source_hit.mob && source_hit.elapsed(e.tick_count) <= gameplay::player_credit_ticks)
                player = source_hit.owner;
        } else {
            entity::Uuid mob{};
            const auto read = [&](const std::optional<gameplay::SnowballThrow>& shot) {
                if (shot && !shot->ownerless) player = shot->owner;
            };
            switch (e.kind) {
            case item:
                // Thrower may name a player in another dimension or an
                // entity in this level. Owner is only a pickup restriction.
                if (const auto source_id = e.item_thrower())
                    player = {source_id->high, source_id->low};
                break;
            case arrow:
                if (const auto& shot = e.arrow().shot) {
                    player = shot->player_owner();
                    mob = shot->mob_owner();
                }
                break;
            case trident:
                if (!e.trident().ownerless) {
                    player = e.trident().owner;
                    mob = e.trident().mob_owner;
                }
                break;
            case firework_rocket: player = e.rocket().owner; break;
            case fishing_bobber: player = e.fishing().owner; break;
            case snowball: read(e.snowball().thrown); break;
            case egg: read(e.egg().thrown); break;
            case experience_bottle: read(e.experience_bottle().thrown); break;
            case ender_pearl: read(e.ender_pearl().thrown); break;
            case splash:
                read(e.splash().thrown);
                mob = e.splash().mob_owner();
                break;
            default: break;
            }
            if (mob != entity::Uuid{}) return mob_origin(frame, ref.dimension, mob);
        }
        if (player == PlayerKey{}) return false;
        // A connected player survives a dimension transfer. Resolve the
        // persistent key against the live roster, never a reused session.
        const auto online = source.sender.online;
        if (online.size() > target_budget) return std::unexpected("Too many player visits.");
        target_budget -= online.size();
        const auto found = std::ranges::find(online, player, &CommandPlayer::key);
        if (found == online.end()) {
            if (e.kind == item || relation == Relation::attacker) return mob_origin(frame, ref.dimension, {player.hi, player.lo});
            return false;
        }
        if (auto ok = bind(frame, *found, ExecutionPlayer::Mode::as, false); !ok)
            return std::unexpected(std::move(ok.error()));
        return true;
    }

    std::expected<bool, std::string> modify(const Modifier& modifier, Frame& frame) {
        if (const auto* relation = std::get_if<Relation>(&modifier)) return relate(frame, *relation);
        if (const auto* over = std::get_if<Over>(&modifier)) return surface(frame, over->surface);
        if (const auto* store = std::get_if<StoreScore>(&modifier)) return bind_store(*store, frame);
        if (const auto* store = std::get_if<BlockTarget>(&modifier)) {
            if (!authorized_actor() || !source.read_block || !source.score_reply_available)
                return std::unexpected("An authorized block destination is required.");
            if (!current) current = readable(source, queue);
            if (!*current || report.writes != block_data_writes)
                return std::unexpected("A settled block destination is required.");
            auto pos = frame.origin;
            if ((frame.uncertain & store->position.relative_axes()) || !resolve(store->position, frame, pos))
                return false;
            auto box = source.engine.block_entity(frame.level, pos);
            if (!box || !*box) return false;
            // The redirect requires a block entity. A valid block entity
            // that ignores this field still lets the leaf command run.
            const bool analog = store->field == StoreBlock::Field::output_signal;
            if (analog ? (**box).kind != gameplay::BlockType::comparator : !(**box).program) return true;
            if (bound_keys == max_score_targets) return std::unexpected("Too many command destinations.");
            ++bound_keys;
            StoreBlock target{pos, (**box).order, store->field, store->type, store->scale};
            stored.push_back({frame.stores, store->success, {}, {}, std::pair{frame.level, target}});
            frame.stores = stored.size();
            return true;
        }
        if (const auto* store = std::get_if<StoreStorage>(&modifier)) {
            if (!authorized_actor() || !source.read_storage || !source.store_numeric || !source.score_reply_available)
                return std::unexpected("An authorized storage destination is required.");
            if (bound_keys == max_score_targets) return std::unexpected("Too many command destinations.");
            ++bound_keys;
            stored.push_back({frame.stores, store->success, {}, store});
            frame.stores = stored.size();
            return true;
        }
        if (const auto* store = std::get_if<StoreEntity>(&modifier)) {
            if (!authorized_actor() || !source.read_entity || !source.allow_operations)
                return std::unexpected("An authorized entity destination is required.");
            if (bound_keys == max_score_targets) return std::unexpected("Too many command destinations.");
            EntityTarget body;
            if (actor_target(frame, store->token)) {
                const auto selected = actors(frame, store->token, false);
                if (!selected) return std::unexpected(selected.error());
                if (!selected->size()) {
                    inventory_error.key = "argument.entity.notfound.entity";
                    return std::unexpected("No entity takes this result.");
                }
                if (!selected->user) body = selected->mobs.front();
            } else {
                const auto player = target(frame, store->token, false);
                if (!player) return std::unexpected(std::string(player.error()));
                if (!*player) return false;
            }
            // A player keeps what it has, and the command still runs.
            if (!body.id.value) return true;
            ++bound_keys;
            stored.push_back({frame.stores, store->success, {}, {}, {}, store, body});
            frame.stores = stored.size();
            return true;
        }
        if (const auto* player = std::get_if<ExecutionPlayer>(&modifier)) {
            if (actor_target(frame, player->token)) {
                const auto selected = actors(frame, player->token, false);
                if (!selected) return std::unexpected(selected.error());
                if (!selected->size()) return false;
                auto ok = selected->user ? bind(frame, *selected->user, player->mode, player->eyes)
                                         : bind(frame, selected->mobs.front(), player->mode, player->eyes);
                if (!ok) return std::unexpected(std::move(ok.error()));
                return true;
            }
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
            if (!within_border(p) || !gameplay::entity_level(source.bundle, source.bundle.shape(frame.level), p.y))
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

    // A command that stores its result needs the same arithmetic as a
    // later guard, including wraparound, swaps and failed division.
    std::expected<ScoreResult, std::string> stage_score(ScoreWrites& group, bool top, bool capture) {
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
        ScoreResult result{0};
        if (capture) {
            auto current_board = read_board();
            if (!current_board) return std::unexpected(current_board.error());
            if (!preview) preview.emplace(**current_board);
            std::uint32_t total{};
            bool enabling{};
            for (std::size_t i = 0; i < count; ++i) {
                const auto value = preview->apply(group.entries[i]);
                if (!value) {
                    const auto* option = std::get_if<ScoreControl>(&group.entries[i].write);
                    if (option && option->action == ScoreControl::Action::enable && value.error() == ScoreError::unchanged_slot) {
                        enabling = true;
                        continue;
                    }
                    if (count != 1 || value.error() == ScoreError::capacity)
                        return std::unexpected("Score group cannot be applied atomically.");
                    result = std::unexpected(value.error());
                } else if ((i + 1) % group.sources == 0) total += static_cast<std::uint32_t>(*value);
            }
            if (enabling && !total) result = std::unexpected(ScoreError::unchanged_slot);
            else if (result) result = static_cast<std::int32_t>(total);
        }
        score_writes += count;
        report.admissions += count;
        report.last_score = first + report.admissions - 1;
        if (top) {
            report.reply = Reply::score;
            report.score_receipts = count;
            report.score_sources = group.sources;
            if (capture) report.direct_score = report.last_score;
        }
        for (auto& write : group.entries) changes.emplace_back(std::move(write));
        if (capture) inspected = changes.size();
        return result;
    }

    std::expected<void, std::string> deliver(const Frame& frame, bool success, std::int32_t value) {
        if (source.block_source && root_invocation == frame.invocation) block_result = success;
        if (frame.forwarding) frame.invocation->answer = FunctionExit{success, value};
        return store_result(frame.stores, success, value);
    }

    std::expected<void, std::string> store_result(std::size_t index, bool success, std::int32_t value) {
        if (!index) return {};
        // Each link is an execute modifier. Apply at most max_modifiers
        // in command order so a second assignment can replace the first.
        const auto& output = stored[index - 1];
        if (auto prior = store_result(output.prior, success, value); !prior) return prior;
        if (output.keys.size() > max_score_targets - score_writes)
            return std::unexpected("Score assignment limit exceeded.");
        const auto result = output.success ? std::int32_t{success} : value;
        if (output.block) {
            const auto& [level, target] = *output.block;
            auto box = source.engine.block_entity(level, target.pos);
            if (!box || !*box) return {};
            project_opening(**box, level, target.pos);
            auto edit = gameplay::command_cell::result_change(**box, target, result);
            if (!edit) return {};
            if (report.writes >= max_writes) return std::unexpected("Block assignment limit exceeded.");
            if (edit->output) changed_outputs[{level, target.pos}] = edit->output->after;
            else changed_programs[{level, target.pos}] = edit->after;
            changes.emplace_back(BlockEdit{level, std::move(*edit)});
            ++block_data_writes;
            ++report.writes;
            ++report.admissions;
            return {};
        }
        if (output.entity) return store_in_entity(*output.entity, output.body, result);
        if (const auto* target = output.storage) {
            if (placement_pending(true))
                return std::unexpected("Placement results are pending. Retry after publication.");
            // Charge attempts too, even when a large root stays unchanged.
            if (++storage_writes > 64) return std::unexpected("Storage assignment limit exceeded.");
            const auto first = queue.next_admission();
            if (!first || first >= INT64_MAX - report.admissions)
                return std::unexpected("Command admission counter exhausted.");
            auto number = storage_edit::number(target->path, result);
            if (!number) return std::unexpected("Non-finite storage result.");
            auto write = source.store_numeric(target->path.id, target->path.path, std::move(*number), first + report.admissions);
            if (!write) return std::unexpected(write.error());
            if (*write) {
                storage_counts.clear();
                changes.emplace_back(std::move(**write));
                ++report.admissions;
            }
            return {};
        }
        ScoreWrites group;
        group.entries.reserve(output.keys.size());
        for (const auto& key : output.keys)
            group.entries.push_back(ScoreMutation{ScoreMutation::Set{key, result}});
        const auto staged = stage_score(group, false, true);
        if (!staged) return std::unexpected(staged.error());
        if (!*staged) {
            const auto board = read_board();
            const auto blocked = [&](const ScoreKey& key) {
                const auto found = (**board).objectives().find(key.objective());
                return found != (**board).objectives().end() && readonly_score(found->second.settings.criterion);
            };
            if (source.spoken && source.item_error && board && std::ranges::any_of(output.keys, blocked))
                source.item_error->failure = CommandFailure{"command.failed", {"Cannot modify read-only score"}};
            return std::unexpected("Score destination no longer available.");
        }
        return {};
    }

    // The changed fields of an entity that is not a player.
    static std::expected<EditEntity, std::string> entity_edit(const EntityTarget& target, const protocol::nbt::Tag& before, const protocol::nbt::Tag& after, std::int32_t value) {
        EditEntity op{{target.id, target.uuid.high, target.uuid.low, target.dimension}, {}, {}, value};
        auto fields = protocol::nbt::Tag::compound();
        for (std::size_t i = 0; i < after.keys().size(); ++i) {
            const auto* old = before.find(after.keys()[i]);
            if (!old || *old != after.items()[i]) fields.set(after.keys()[i], after.items()[i]);
        }
        for (const auto& key : before.keys())
            if (!after.find(key)) op.removed.push_back(key);
        if (!protocol::nbt::encodable(fields)) return std::unexpected("The entity data is too large.");
        protocol::Writer out;
        protocol::nbt::write_network(out, fields);
        const auto bytes = std::as_bytes(std::span(out.bytes()));
        op.fields.assign(reinterpret_cast<const char*>(bytes.data()), bytes.size());
        if (!valid_operation(WorldOperation{op})) return std::unexpected("The entity data is too large.");
        return op;
    }

    std::expected<void, std::string> store_in_entity(const StoreEntity& target, const EntityTarget& ref, std::int32_t result) {
        if (++storage_writes > 64 || report.writes >= max_writes) return std::unexpected("Entity assignment limit exceeded.");
        const auto body = source.engine.entity(ref.dimension, ref.id);
        if (!body || body->uuid != ref.uuid) return {};
        const auto root = source.read_entity(*body, {});
        auto number = storage_edit::number(target.number, result);
        if (!root || !number) return std::unexpected("Entity data is unavailable.");
        storage_edit::Edit edit{storage_edit::Operation::set};
        edit.values.push_back(std::move(*number));
        const auto next = view::storage::edited_root(*root, {target.number.path, target.path}, edit, source.bundle.protocol == 772);
        if (!next) return {}; // a path that leads nowhere stores nothing
        auto op = entity_edit(ref, *root, next->data, 1);
        if (!op) return std::unexpected(std::move(op.error()));
        StoredPlacement job;
        job.from = job.to = block_of(body->position);
        job.return_only = true;
        job.operation = std::move(*op);
        if (!job.valid(ref.dimension)) return std::unexpected("Invalid entity assignment.");
        entities_stale = true;
        changes.emplace_back(Spawn{ref.dimension, std::make_shared<const CommandBody>(std::move(job))});
        ++report.writes;
        ++report.admissions;
        return {};
    }

    std::expected<void, std::string> team_action(const TeamLine& line, const Frame& frame, bool top, bool fork) {
        if (!source.sender.allowed || !source.scores || !source.score_reply_available ||
            (top && source.score_reply_slots < (frame.capturing() ? 2u : 1u)))
            return std::unexpected("Team command unavailable for this source.");
        const auto board = read_board();
        if (!board) return std::unexpected(board.error());
        if (line.listing) {
            const auto& name = line.operation.team;
            ScoreQuery query{name.empty() ? ScoreQuery::team_list : ScoreQuery::team_roster, {}, name};
            const auto value = score_query_result(**board, query);
            if (top) {
                report.reply = Reply::score_read;
                report.query = std::move(query);
            } else {
                report.last_read = value;
                ++report.reads;
            }
            return deliver(frame, value.has_value(), value.value_or(0));
        }
        ScoreWrites group;
        const auto add = [&](std::string_view member) {
            if (group.entries.size() == max_score_targets) return false;
            auto op = line.operation;
            op.member = member;
            if (!op.valid()) return false;
            group.entries.push_back(ScoreMutation{std::move(op)});
            return true;
        };
        const auto& target = line.target;
        if (target == "*") {
            if ((*board)->holder_count() > max_score_targets) return std::unexpected("Too many team targets.");
            for (const auto& member : (*board)->holders())
                if (!add(member)) return std::unexpected("Invalid score holder.");
        } else if (!target.starts_with('@')) {
            if (!add(target)) return std::unexpected("Invalid team operation.");
        } else if (actor_target(frame, target)) {
            const auto refs = actor_group(frame, target);
            if (!refs) return std::unexpected(refs.error());
            if (refs->empty() && source.spoken) return refuse({"argument.entity.notfound.entity"}, frame, top, fork);
            const std::span<const CommandPlayer> roster = projected_roster ?
                std::span<const CommandPlayer>(*projected_roster) : source.sender.online;
            for (const auto& ref : *refs) {
                if (ref.id.value) {
                    if (ref.uuid == entity::Uuid{} || !add(ref.uuid.text()))
                        return std::unexpected("Invalid entity team target.");
                } else {
                    const auto player = std::ranges::find(roster, PlayerKey{ref.uuid.high, ref.uuid.low}, &CommandPlayer::key);
                    if (player == roster.end() || !add(player->name))
                        return std::unexpected("Invalid player team target.");
                }
            }
        } else {
            const auto players = player_group(frame, target);
            if (!players) return std::unexpected(players.error());
            for (const auto* player : *players)
                if (!add(player->name)) return std::unexpected("Invalid player team target.");
        }
        if (group.entries.empty()) return deliver(frame, false, 0);
        const auto value = stage_score(group, top, true);
        if (!value) return std::unexpected(value.error());
        return deliver(frame, value->has_value(), value->value_or(0));
    }

    // The entities a name, a UUID or a selector stands for. A player has
    // the runtime id zero.
    std::expected<std::vector<EntityTarget>, std::string> everyone(const Frame& frame, std::string_view token) {
        if (actor_target(frame, token)) return actor_group(frame, token);
        const auto players = player_group(frame, token);
        if (!players) return std::unexpected(players.error());
        std::vector<EntityTarget> out;
        for (const auto* player : *players) out.push_back({player->dimension, {}, {player->key.hi, player->key.lo}});
        return out;
    }

    // What the dynamic parts of a text component read in this frame.
    text::Source text_source(const Frame& frame) {
        using protocol::nbt::Tag;
        const bool modern = source.bundle.protocol == 772;
        text::Source out;
        out.names = [this, &frame, modern](std::string_view token) -> std::optional<std::vector<Tag>> {
            const auto found = everyone(frame, token);
            const auto* tables = protocol::ContentTables::for_protocol(source.bundle.protocol);
            if (!found || !tables) return {};
            std::vector<Tag> names;
            for (const auto& ref : *found) {
                if (!ref.id.value) {
                    const auto* player = roster_player(ref.uuid);
                    if (!player) return {};
                    names.push_back(view::player_label(source.scores, {ref.uuid.high, ref.uuid.low}, std::string(player->name), modern));
                    continue;
                }
                const auto body = source.engine.entity(ref.dimension, ref.id);
                auto name = body && body->uuid == ref.uuid ? view::data_entity_name(*body, *tables) : std::nullopt;
                if (!name) return {};
                names.push_back(std::move(*name));
            }
            return names;
        };
        out.score = [this, &frame](std::string_view holder, std::string_view objective) -> text::Source::Score {
            const auto board = source.scores ? read_board() : std::unexpected(std::string());
            if (!board) return std::unexpected("");
            std::string name(holder);
            if (holder.starts_with('@')) {
                const auto found = everyone(frame, holder);
                if (!found) return std::unexpected("");
                if (found->size() > 1) return std::unexpected("argument.entity.toomany");
                if (found->empty()) return std::nullopt;
                const auto* player = found->front().id.value ? nullptr : roster_player(found->front().uuid);
                name = player ? std::string(player->name) : found->front().uuid.text();
            }
            const auto value = (*board)->get({name, objective});
            if (!value) return std::nullopt;
            const auto& settings = (*board)->objectives().find(objective)->second.settings;
            const auto row = settings.rows.find(name);
            using Format = ScoreFormat::Kind;
            const auto& format = row != settings.rows.end() && row->second.format.kind != Format::inherited ? row->second.format : settings.format;
            auto shown = format.value;
            if (format.kind == Format::blank) shown = {};
            else if (format.kind != Format::fixed) shown.text = std::to_string(*value);
            return styled_literal(shown);
        };
        out.values = [this, &frame](std::string_view kind, std::string_view where, std::string_view path) -> std::optional<std::vector<Tag>> {
            auto steps = nbt_path::parse(path);
            if (!steps) return {};
            std::vector<Tag> roots;
            const auto field = std::string_view(steps->front().key);
            if (kind == "entity") {
                const auto found = everyone(frame, where);
                if (!found) return {};
                for (const auto& ref : *found) {
                    CommandSource::DataField root;
                    if (!ref.id.value) root = source.read_player ? source.read_player({ref.uuid.high, ref.uuid.low}, field) : std::nullopt;
                    else if (const auto body = source.engine.entity(ref.dimension, ref.id); body && source.read_entity)
                        root = source.read_entity(*body, field);
                    if (!root) return {};
                    roots.push_back(std::move(*root));
                }
            } else {
                DataTest test{kind == "block" ? DataTest::Kind::block : DataTest::Kind::storage, storage_name(where), *steps};
                Position pos;
                if (kind == "block" && !pos.parse(command_words(where), source.bundle)) return {};
                auto root = read_root(test, pos, frame, nullptr);
                if (!root) {
                    const bool absent = inventory_error.key == "commands.data.block.invalid";
                    if (absent) inventory_error = {};
                    return absent ? std::optional<std::vector<Tag>>(std::in_place) : std::nullopt;
                }
                roots.push_back(std::move(*root));
            }
            std::vector<Tag> out;
            for (auto& root : roots)
                if (auto values = nbt_path::select(std::move(root), *steps)) std::ranges::move(*values, std::back_inserter(out));
            return out;
        };
        return out;
    }

    static std::string storage_name(std::string_view id) {
        if (id.starts_with(':')) id.remove_prefix(1);
        return id.contains(':') ? std::string(id) : "minecraft:" + std::string(id);
    }

    std::expected<void, std::string> data_get(const DataRead& read, const Frame& frame, bool top, bool fork) {
        using protocol::nbt::TagType;
        if (top && source.score_reply_slots < (frame.capturing() ? 2u : 1u))
            return std::unexpected("Too few reply slots for data query.");
        const auto failed = [&](std::string_view key, std::string_view detail = {}) -> std::expected<void, std::string> {
            if (auto ok = deliver(frame, false, 0); !ok) return ok;
            if (top) {
                report.reply = Reply::failed;
                if (source.item_error) *source.item_error = {key, {}, std::string(detail)};
            }
            return {};
        };
        DataAnswer answer;
        auto root = read_root(read.test, read.pos, frame, &answer);
        if (!root) {
            // Unloaded positions and known missing targets are command
            // failures. Unsupported fields cannot safely store a zero.
            if (inventory_error.key.empty()) return std::unexpected(root.error());
            const auto key = inventory_error.key;
            inventory_error = {};
            return failed(key);
        }
        if (read.test.path.empty()) {
            answer.value = std::move(*root);
            answer.result = 1;
        } else {
            auto values = nbt_path::select(std::move(*root), read.test.path);
            if (!values) {
                const auto prefix = values.error();
                if (!prefix) return std::unexpected("Data result limit exceeded.");
                return failed("arguments.nbtpath.nothing_found", std::string_view(read.path).substr(0, prefix));
            }
            if (values->size() != 1) return failed("commands.data.get.multiple");
            answer.path = read.path;
            answer.scale = read.scale;
            answer.value = std::move(values->front());
            const auto& value = answer.value;
            if (value.type() >= TagType::byte_ && value.type() <= TagType::double_) {
                const auto number = value.type() <= TagType::long_ ? double(value.integer()) : value.real();
                const auto scaled = read.scale ? number * *scale_value(*read.scale) : number;
                if (!std::isfinite(scaled)) return std::unexpected("Non-finite data result.");
                // The server first narrows to a signed integer and then
                // decrements if the input is smaller. Below INT_MIN the
                // decrement wraps to INT_MAX, also for unscaled long tags.
                const auto n = std::int32_t(std::clamp(scaled, double(INT32_MIN), double(INT32_MAX)));
                answer.result = scaled < n ? (n == INT32_MIN ? INT32_MAX : n - 1) : n;
            } else if (read.scale) return failed("commands.data.get.invalid", read.path);
            else if (value.type() == TagType::string) {
                const auto units = utf16_length(value.text(), INT32_MAX);
                if (!units) return std::unexpected("Unsupported string length.");
                answer.result = static_cast<std::int32_t>(*units);
            } else if (value.type() == TagType::list || value.type() == TagType::compound)
                answer.result = static_cast<std::int32_t>(value.items().size());
            else if (nbt_path::array(value)) answer.result = static_cast<std::int32_t>(value.array().size());
            else return std::unexpected("Unsupported data value.");
        }
        if (auto ok = deliver(frame, true, answer.result); !ok) return ok;
        answer.forked = !top && fork && source.spoken;
        if ((top || answer.forked) && source.answer_data && !source.answer_data(answer))
            return std::unexpected("Data reply unavailable.");
        if (top) report.reply = Reply::data;
        else if (answer.forked) report.silent_return = true;
        return {};
    }

    // What the edit makes of the data, or why it fails.
    view::storage::Result<view::storage::EditedRoot> edited(const protocol::nbt::Tag& root, const StorageOperation& op, CommandSource::DataField input) const {
        const bool modern = source.bundle.protocol == 772;
        const auto edit = view::storage::resolved_edit(op.command, modern, std::move(input));
        if (!edit) return std::unexpected(edit.error());
        return view::storage::edited_root(root, {op.command.target.token, op.command.target.steps}, *edit, modern);
    }

    std::expected<void, std::string> change_entity(const StorageOperation& op, const Frame& frame, bool top, bool fork,
                                                   CommandSource::DataField input) {
        const DataTest whole{DataTest::Kind::entity, op.entity, {}};
        DataAnswer answer;
        const auto root = read_root(whole, {}, frame, &answer);
        if (std::holds_alternative<PlayerKey>(answer.subject)) {
            inventory_error = {};
            // Recorded: a path that finds nothing to remove is the first thing to fail.
            if (op.command.edit.action == storage_edit::Operation::remove && !op.command.target.steps.empty()) {
                const auto fields = read_root({DataTest::Kind::entity, op.entity, op.command.target.steps}, {}, frame, nullptr);
                inventory_error = {};
                if (fields)
                    if (auto result = edited(*fields, op, {}); !result && result.error().reason.type() != protocol::nbt::TagType::string)
                        return refuse_text(std::move(result.error().reason), frame, top);
            }
            return refuse({"commands.data.entity.invalid"}, frame, top, fork);
        }
        if (!root) {
            if (inventory_error.key.empty()) return std::unexpected(root.error());
            const auto key = std::exchange(inventory_error, {}).key;
            return refuse({std::string(key)}, frame, top, fork);
        }
        auto result = edited(*root, op, std::move(input));
        if (!result) {
            if (result.error().reason.type() == protocol::nbt::TagType::string) return std::unexpected("Unsupported entity data change.");
            return refuse_text(std::move(result.error().reason), frame, top);
        }
        auto edit = entity_edit(std::get<EntityTarget>(answer.subject), *root, result->data, std::max(result->modified, 1));
        if (!edit) return std::unexpected(std::move(edit.error()));
        StoredPlacement job;
        job.from = job.to = block_of(origin(frame));
        job.operation = std::move(*edit);
        return defer_operation(std::move(job), frame, top, fork);
    }

    // Recorded: 1.21.4 drops a name that is no text. 1.21.8 reads a list as its first part with the others behind it.
    [[nodiscard]] bool readable_name(const protocol::nbt::Tag& name) const {
        if (source.bundle.protocol == 772 || !source.components) return true;
        const auto* codec = protocol::ComponentCodec::for_protocol(source.bundle.protocol);
        const auto type = codec ? codec->type_id("minecraft:custom_name") : std::nullopt;
        return name.type() == protocol::nbt::TagType::string && type && item_metadata::text_value(*codec, *type, name, *source.components).has_value();
    }
    [[nodiscard]] protocol::nbt::Tag with_block_name(const protocol::nbt::Tag& data, const protocol::nbt::Tag& name, bool readable) const {
        using namespace protocol::nbt;
        const auto protocol = source.bundle.protocol;
        std::optional<Tag> read;
        if (!readable) read = {};
        else if (name.type() == TagType::string) read = name;
        else if (protocol == 772 && name.type() == TagType::compound) read = name;
        else if (protocol == 772 && name.type() == TagType::list && !name.items().empty() &&
                 (name.element() == TagType::string || name.items().front().find("text"))) {
            read = name.items().front();
            if (name.items().size() > 1) {
                if (read->type() == TagType::string) read = Tag(Tag::compound()).set("text", *read);
                auto rest = Tag::list(name.element());
                for (const auto& part : name.items() | std::views::drop(1)) rest.push(part);
                read->set("extra", std::move(rest));
            }
        }
        auto out = Tag::compound();
        for (std::size_t i = 0; i < data.keys().size(); ++i)
            if (data.keys()[i] != "CustomName") out.set(data.keys()[i], data.items()[i]);
            else if (read) out.set("CustomName", *read);
        return out;
    }

    std::expected<void, std::string> change_block(const StorageOperation& op, const Frame& frame, bool top, bool fork,
                                                  CommandSource::DataField input) {
        if (!current) current = readable(source, queue);
        if (source.item_error) source.item_error->pending = !*current;
        if (!*current || report.writes != block_data_writes || report.writes >= max_writes)
            return std::unexpected("Expected a settled block data target.");
        const auto fail = [&](std::string_view key = "commands.data.merge.failed") {
            if (source.spoken) return refuse({std::string(key)}, frame, top, fork);
            if (top) report.reply = Reply::failed;
            return deliver(frame, false, 0);
        };
        auto at = frame.origin;
        if ((op.block->relative_axes() & frame.uncertain) || !resolve(*op.block, frame, at)) return fail();
        auto found = source.engine.block_entity(frame.level, at);
        if (!found || !*found) return fail("commands.data.block.invalid");
        const bool editable = (**found).program || (**found).kind == gameplay::BlockType::comparator;
        if (!editable && !source.spoken && !source.write_contents) return fail();
        auto& box = **found;
        project_opening(box, frame.level, at);
        const auto state = source.engine.block(frame.level, at);
        if (!state) return std::unexpected("Block data is unavailable.");
        auto root = source.read_block(box, *state, at, {});
        if (!root) return std::unexpected("Incomplete block data.");
        const auto version = source.bundle.protocol;
        auto result = edited(*root, op, std::move(input));
        if (!result) {
            if (!source.spoken || result.error().reason.type() == protocol::nbt::TagType::string) return fail();
            return refuse_text(std::move(result.error().reason), frame, top);
        }
        const auto* next = &result->data;
        if (!editable) {
            if (const auto* name = next->find("CustomName"); name && (!root->find("CustomName") || *root->find("CustomName") != *name))
                result->data = with_block_name(result->data, *name, readable_name(*name));
            if (!source.write_contents) {
                if (source.item_error) source.item_error->live = true;
                return std::unexpected("This command needs the running world.");
            }
            if (frame.invocation != root_invocation) return std::unexpected("The lines before it are not in the world yet.");
            // A block that cannot hold the data stays as it is, and the source hears so.
            if (!source.write_contents(frame.level, at, *next)) return fail();
            if (top || fork) {
                auto reply = view::command_feedback::statement(action_reply::block_data(at), {}, version == 772);
                if (!feedback_budget.spend(reply)) return std::unexpected("Data output too large.");
                report.feedback.push_back(std::move(reply));
            }
            if (top) report.reply = Reply::group;
            return deliver(frame, true, result->modified);
        }
        // ChangeBlockData can update the memory or the comparator's
        // signal. Reject a mixed edit before discarding any other field.
        const auto writable = [&](std::string_view key) {
            if (!box.program) return key == "OutputSignal";
            constexpr std::string_view fields[]{"Command", "SuccessCount", "TrackOutput", "UpdateLastExecution",
                "LastExecution", "CustomName", "LastOutput", "auto", "powered", "conditionMet"};
            return std::ranges::find(fields, key) != std::end(fields);
        };
        for (const auto& key : next->keys())
            if (!writable(key) && (!root->find(key) || *root->find(key) != *next->find(key))) return fail();
        for (const auto& key : root->keys())
            if (!writable(key) && !next->find(key)) return fail();
        if (!box.program) {
            using Type = protocol::nbt::TagType;
            const auto* signal = next->find("OutputSignal");
            if (signal && (signal->type() < Type::byte_ || signal->type() > Type::long_)) return fail();
            const auto value = signal ? static_cast<std::int32_t>(signal->integer()) : 0;
            if (value == box.signal) return fail();
            changes.emplace_back(BlockEdit{frame.level, ChangeBlockData{at, {}, {},
                ChangeBlockData::Output{box.signal, value}}});
            changed_outputs[{frame.level, at}] = value;
        } else {
            auto memory = changed_command_data(*next, version);
            if (!memory || *box.program == *memory) return fail();
            CommandRecord after(std::move(*memory));
            changes.emplace_back(BlockEdit{frame.level, ChangeBlockData{at, box.program, after}});
            changed_programs[{frame.level, at}] = std::move(after);
        }
        ++report.admissions;
        ++block_data_writes;
        ++report.writes;
        if (source.spoken && (top || fork)) report.statements.push_back(action_reply::block_data(at));
        if (source.block_source && (top || fork)) {
            auto reply = view::command_feedback::statement(action_reply::block_data(at), {}, version == 772);
            if (!feedback_budget.spend(reply)) return std::unexpected("Data output too large.");
            report.feedback.push_back(std::move(reply));
        }
        if (top) report.reply = Reply::placement;
        return deliver(frame, true, result->modified);
    }

    std::expected<void, std::string> mutate(const StorageOperation& op, const Frame& frame, bool top, bool fork) {
        if (!authorized_actor() || !source.score_reply_available ||
            (op.block ? !source.read_block : !op.entity.empty() ? !source.read_entity || !source.allow_operations
                                                                : !source.read_storage || !source.modify_storage))
            return std::unexpected("An authorized command storage source is required.");
        if (placement_pending(true)) return std::unexpected("Placement results are pending. Retry after publication.");
        if (++storage_writes > 64) return std::unexpected("Storage assignment limit exceeded.");
        report.reads_storage = true;
        CommandSource::DataField input;
        if (op.input) {
            auto root = read_root(op.input->test, op.input->pos, frame, nullptr);
            if (!root) {
                if (inventory_error.key.empty()) return std::unexpected(root.error());
                if (top) {
                    report.reply = Reply::failed;
                    if (source.item_error) *source.item_error = inventory_error;
                }
                inventory_error = {};
                return deliver(frame, false, 0);
            }
            input = std::move(*root);
        }
        if (op.block) return change_block(op, frame, top, fork, std::move(input));
        if (!op.entity.empty()) return change_entity(op, frame, top, fork, std::move(input));
        const auto first = queue.next_admission();
        if (!first || first >= INT64_MAX - report.admissions)
            return std::unexpected("Command admission counter exhausted.");
        auto result = source.modify_storage(op.command, std::move(input), first + report.admissions, top);
        if (!result) return std::unexpected(std::move(result.error()));
        if (result->write) {
            if (result->write->id != op.command.id || !result->write->valid())
                return std::unexpected("Invalid storage assignment.");
            storage_counts.clear();
            changes.emplace_back(std::move(*result->write));
            ++report.admissions;
        }
        // A store modifier can target the same value as this operation.
        // Its source result is fixed before the first callback runs.
        if (top) report.reply = Reply::data;
        return deliver(frame, result->count != 0, result->count);
    }

    // Creates one entity for each source and leaves the rest of the step to
    // Functions::resume.
    std::expected<void, std::string> suspend(const Birth& birth, std::size_t next, std::span<Frame> frames) {
        if (birth.type == "minecraft:player" || birth.type == "minecraft:fishing_bobber") {
            inventory_error.key = "entity.not_summonable";
            inventory_error.name = birth.type;
            return std::unexpected("This entity cannot be summoned.");
        }
        if (!source.sender.allowed || !source.summon_wire) return std::unexpected("Summoning needs an authorized source.");
        auto rest = std::make_shared<Suspension>();
        rest->step = root;
        rest->called = called;
        rest->next = next;
        rest->stored = stored;
        rest->bound_keys = bound_keys;
        const auto line = "summon " + birth.type;
        for (const auto& frame : frames) {
            if (frame.uncertain) return std::unexpected("Wait for the player's accepted position.");
            if (report.writes >= max_writes) return std::unexpected("Too many summoned sources.");
            const auto at = origin(frame);
            if (!within_border(at)) {
                inventory_error.key = "commands.summon.invalidPosition";
                return std::unexpected("Invalid summon position.");
            }
            auto built = prepare_summon(source.bundle, *source.summon_wire, line, frame.level, at);
            if (built.data) {
                StoredPlacement job;
                job.from = job.to = built.block;
                job.return_only = true;
                job.operation = std::move(*built.data);
                built.body = std::make_shared<CommandBody>(std::move(job));
            }
            if (!built.body || !supports_extension({0, *built.body, frame.level}, portal_rules, source.bundle.id) ||
                !source.engine.block(frame.level, built.block)) return std::unexpected("This entity cannot be summoned here.");
            report.summons.push_back(queue.next_admission() + report.admissions);
            changes.emplace_back(Spawn{frame.level, std::move(built.body)});
            ++report.admissions;
            ++report.writes;
            auto& saved = rest->sources.emplace_back(frame);
            saved.invocation = nullptr;
            saved.actor = nullptr;
        }
        entities_stale = true;
        report.reply = Reply::skipped;
        report.suspended = std::move(rest);
        return {};
    }

    // Returns, missing functions and empty tags take nothing from the chain.
    bool costs_nothing(const Step& step) const {
        if (std::holds_alternative<LiteralReturn>(step.action)) return true;
        if (const auto* failure = std::get_if<CommandFailure>(&step.action)) return failure->key.starts_with("arguments.function.") || failure->key.starts_with("commands.function.");
        const auto* call = std::get_if<std::size_t>(&step.action);
        if (!call) return false;
        return *call >= programs.size() || !programs[*call].error.empty() || (programs[*call].tag && programs[*call].steps.empty());
    }

    std::expected<void, std::string> collect(const Step& step, Frame frame, bool top) {
        return collect(step, std::span(&frame, 1), 0, top);
    }

    std::expected<void, std::string> collect(const Step& step, std::span<Frame> frames, std::size_t first, bool top) {
        // Compute a whole modifier across the current contexts before
        // planning any action. A sibling write cannot change who qualified.
        std::vector<Frame> expanded;
        const bool charged = !top || !std::holds_alternative<std::size_t>(step.action);
        if (charged && ++report.steps > step_limit) return std::unexpected("Command chain limit exceeded.");
        for (const auto& modifier : std::span(step.modifiers).subspan(first)) {
            if (frames.size() > max_source_modifiers - visits)
                return std::unexpected("Too many command modifiers.");
            visits += frames.size();
            if (std::holds_alternative<ReturnRun>(modifier)) {
                if (!source.sender.allowed) return std::unexpected("An authorized return is required.");
                // The first source reaching a return owns the rest of
                // this invocation. Later forks cannot resume its siblings.
                frames = frames.first(1);
                frames.front().forwarding = true;
                frames.front().invocation->answer = FunctionExit{false, 0};
                continue;
            }
            if (const auto* birth = std::get_if<Birth>(&modifier)) {
                if (!top || frames.front().forwarding || &step != root.get())
                    return std::unexpected("A summoned source needs a command of its own.");
                const auto ok = suspend(*birth, static_cast<std::size_t>(&modifier - step.modifiers.data()) + 1, frames);
                if (!ok && !inventory_error.key.empty() && source.item_error) {
                    // Behind a fork the failure of one source stays silent.
                    inventory_error.silent = report.quiet;
                    *source.item_error = std::move(inventory_error);
                }
                return ok;
            }
            // A function condition counts once for each source, where it runs.
            // At the end of the chain the others still find the sources of a
            // function, which is announced and does not run.
            if (!function_test(modifier) && !pay() &&
                (std::holds_alternative<Birth>(modifier) || std::holds_alternative<std::monostate>(step.action))) return {};
            const auto* player = std::get_if<ExecutionPlayer>(&modifier);
            const auto* relation = std::get_if<Relation>(&modifier);
            if ((player && player->group) || (relation && *relation == Relation::passengers)) {
                std::vector<Frame> next;
                for (const auto& current : frames)
                    if (auto ok = player ? expand(*player, current, next) : passengers(current, next); !ok) return ok;
                if (charged && next.size() > frames.size()) {
                    report.steps += next.size() - frames.size();
                    if (report.steps > step_limit) return std::unexpected("Command chain limit exceeded.");
                }
                expanded = std::move(next);
                frames = expanded;
            } else {
                const bool terminal = &modifier == &step.modifiers.back() &&
                                      std::holds_alternative<std::monostate>(step.action);
                if (terminal && frames.front().forwarding) frames = frames.first(1);
                const auto* guard = std::get_if<Condition>(&modifier);
                const bool numeric = terminal && guard &&
                    (std::holds_alternative<InventoryTest>(guard->target) ||
                     std::holds_alternative<DataTest>(guard->target) ||
                     std::holds_alternative<EntityTest>(guard->target));
                const bool counted = top && numeric;
                const bool area = guard && std::holds_alternative<AreaTest>(guard->target);
                const bool direct = top && terminal && guard && !numeric &&
                    (source.spoken || frames.front().stores || area || std::holds_alternative<BiomeTest>(guard->target));
                if (direct) report.conditions.emplace();
                if (counted) report.items.emplace().unless = guard->unless;
                std::size_t size{};
                for (auto& current : frames) {
                    const auto match = modify(modifier, current);
                    if (cut && function_test(modifier)) return {};
                    if (pending_guard) {
                        const auto gate = *std::exchange(pending_guard, std::nullopt);
                        if (!match || !guard || current.forwarding || frames.size() != 1 ||
                            &modifier != &step.modifiers.back() || terminal)
                            return std::unexpected("Placement conditions require one terminal branch per call.");
                        auto& scope = *current.invocation;
                        const auto opposite = gate.open == StoreWhen::changed ? StoreWhen::unchanged : StoreWhen::changed;
                        scope.branch = Branch{gate.receipt, StoreWhen::always};
                        report.placements.at(gate.receipt - 1).function.conditional = true;
                        auto returned = compile_branch(step, current, gate);
                        if (!returned) return std::unexpected(returned.error());
                        if (*returned) scope.branch->open = opposite;
                        if (top) report.silent_return = true;
                        return {};
                    }
                    if (!match) {
                        // Only known command failures produce a stored zero.
                        // Unknown projections and uncommitted reads abort
                        // preflight even under a negative condition.
                        if (terminal && current.capturing() && (inventory_error.key == "argument.pos.unloaded" ||
                            inventory_error.key == "argument.pos.outofworld" ||
                            inventory_error.key == "commands.execute.blocks.toobig")) {
                            if (auto ok = deliver(current, false, 0); !ok) return ok;
                            if (top && frames.size() == 1 && source.item_error)
                                *source.item_error = std::move(inventory_error);
                            inventory_error = {};
                            continue;
                        }
                        if (top && !inventory_error.key.empty() && source.item_error) {
                            inventory_error.silent = !terminal && !store_modifier(modifier) && !std::holds_alternative<Over>(modifier);
                            *source.item_error = std::move(inventory_error);
                        }
                        return std::unexpected(match.error());
                    }
                    if (terminal && current.capturing()) {
                        int result = *match ? 1 : 0;
                        if (*match && guard && !guard->unless) {
                            if (numeric) result = last_count;
                            else if (area) result = *last_area_count;
                        }
                        if (auto ok = deliver(current, *match, result); !ok) return ok;
                    }
                    if (*match || (source.spoken && top ? !report.quiet : frames.size() == 1)) {
                        if (counted) report.items->counts.push_back(last_count);
                        if (direct) report.conditions->push_back({*match, area ? last_area_count : std::nullopt});
                    }
                    if (*match) frames[size++] = current;
                }
                if (terminal) {
                    if (top && source.block_source) report.block_tests += size;
                    if (top) report.reply = size ? Reply::passed : Reply::failed;
                    return {};
                }
                report.skipped += frames.size() - size;
                frames = frames.first(size);
            }
            if (frames.empty()) {
                // The modifiers behind it count although nobody is left.
                for (const auto& later : std::span(step.modifiers).subspan(&modifier - step.modifiers.data() + 1))
                    if (!function_test(later) && !std::holds_alternative<ReturnRun>(later) && !pay()) break;
                if (top && source.bundle.rules->id == portal_rules &&
                    (source.spoken || std::holds_alternative<std::monostate>(step.action) ||
                     std::ranges::any_of(step.modifiers, store_modifier)))
                    report.conditions.emplace();
                if (top) report.reply = Reply::skipped;
                return {};
            }
        }
        if (frames.front().forwarding || (std::holds_alternative<LiteralReturn>(step.action) &&
                                          !(top && source.block_source)))
            frames = frames.first(1);
        const bool group = frames.size() > 1;
        if (top && group) report.reply = Reply::group;
        // The interpreter counts a call when it begins.
        const bool call = source.split_calls && std::holds_alternative<std::size_t>(step.action) &&
                          frames.front().invocation == root_invocation;
        const bool free = call || costs_nothing(step);
        if (free && top && chain) chain->free = true;
        for (const auto& branch : frames) {
            if (!call && (cut || (!free && !pay()))) break;
            const bool record = source.block_source && top;
            if (record) block_result.reset();
            if (auto ok = action(step, branch, top && !group, top && group); !ok) return ok;
            if (record) report.block_branches.push_back({report.admissions, block_result});
        }
        return {};
    }

    bool stored_position(const Position& pos, const Frame& frame, BlockPos& at) const {
        // Invalid world bounds are an execution failure with result zero.
        // Only reject a coordinate that the replay cannot represent.
        if (!pos.local) return pos.x.resolve(at.x) && pos.y.resolve(at.y) && pos.z.resolve(at.z);
        const auto point = local_point(frame, *pos.local);
        constexpr auto fits = [](double v) { return v >= INT32_MIN && v < double{INT32_MAX} + 1; };
        if (!point || !fits(point->x) || !fits(point->y) || !fits(point->z)) return false;
        const auto block = [](double v) { return static_cast<std::int32_t>(std::floor(v)); };
        at = {block(point->x), block(point->y), block(point->z)};
        return true;
    }

    // Local stores fire before stores bound to an enclosing call.
    // Flatten each chain separately while preserving modifier order.
    std::expected<void, std::string> append_targets(StoredPlacement& body, DimensionId level, std::size_t stores,
            StoreWhen when = StoreWhen::always, LiteralReturn result = {}) {
        const auto offset = body.stores.size();
        for (auto i = stores; i; i = stored[i - 1].prior) {
            const auto& target = stored[i - 1];
            if (target.entity) return std::unexpected("An entity cannot take the result of this command.");
            const auto value = target.success ? std::int32_t(result.success) : result.value;
            const bool measured = when == StoreWhen::always;
            const std::size_t count = target.storage || target.block ? 1 : target.keys.size();
            if (count > StoredPlacement::max_targets - deferred_targets)
                return std::unexpected("Placement destination limit exceeded.");
            deferred_targets += count;
            if (target.block) {
                if (target.block->first != level)
                    return std::unexpected("A delayed block destination must be in the placement dimension.");
                body.stores.push_back({measured && target.success, target.block->second, when, measured ? 0 : value});
            } else if (target.storage) {
                if (++storage_writes > 64) return std::unexpected("Storage assignment limit exceeded.");
                body.stores.push_back({measured && target.success, target.storage->path, when, measured ? 0 : value});
                deferred_storage = true;
                storage_counts.clear();
            } else {
                if (count > max_score_targets - score_writes)
                    return std::unexpected("Score assignment limit exceeded.");
                score_writes += count;
                body.stores.push_back({measured && target.success, target.keys, when, measured ? 0 : value});
                deferred_scores = true;
            }
        }
        std::reverse(body.stores.begin() + offset, body.stores.end());
        return {};
    }

    // Compile a conditional continuation into typed assignments on the
    // original admission. No reads depend on a guessed placement result.
    std::expected<bool, std::string> compile_branch(const Step& step, const Frame& frame, Branch branch) {
        auto& receipt = report.placements.at(branch.receipt - 1);
        auto& body = receipt.command;
        auto& reply = receipt.function;
        if (branch.open == StoreWhen::always) return std::unexpected("Missing placement predicate.");
        const auto* literal = std::get_if<LiteralReturn>(&step.action);
        if (literal) {
            if (auto ok = append_targets(body, receipt.dimension, frame.stores, branch.open, *literal); !ok)
                return std::unexpected(ok.error());
            for (const auto* scope = frame.invocation; scope; scope = scope->parent) {
                if (scope->needs_value)
                    return std::unexpected("A tag aggregate requires a published placement result.");
                if (auto ok = append_targets(body, receipt.dimension, scope->stores, branch.open, *literal); !ok)
                    return std::unexpected(ok.error());
            }
            (branch.open == StoreWhen::changed ? reply.changed : reply.unchanged) = literal->value;
        } else if (const auto* change = std::get_if<StorageAction>(&step.action)) {
            using Kind = StoreEdit::Kind;
            using Op = storage_edit::Operation;
            const auto& action = (*change)->command;
            if (frame.stores || !authorized_actor() || !source.modify_storage || !source.read_storage ||
                !source.score_reply_available || action.source || (*change)->input || (*change)->block || !(*change)->entity.empty())
                return std::unexpected("An authorized literal storage edit is required.");
            if (++storage_writes > 64 || ++deferred_targets > StoredPlacement::max_targets)
                return std::unexpected("Too many placement assignments.");
            StorePath path{action.id, action.target.token};
            auto& edit = path.edit.emplace();
            switch (action.edit.action) {
            case Op::set: edit.kind = Kind::set; break;
            case Op::merge: edit.kind = Kind::merge; break;
            case Op::insert: edit.kind = Kind::insert; edit.index = action.edit.index; break;
            case Op::remove: edit.kind = Kind::remove; break;
            }
            if (edit.kind != Kind::remove) {
                if (action.edit.values.size() != 1) return std::unexpected("Expected one storage literal.");
                protocol::Writer writer;
                protocol::nbt::write_network(writer, action.edit.values.front());
                auto value = StorageLiteral::read(writer.bytes());
                if (!value) return std::unexpected("Unsupported storage literal.");
                edit.literal = std::move(*value);
            }
            body.stores.push_back({false, std::move(path), branch.open});
            deferred_storage = true;
            storage_counts.clear();
        } else if (const auto* score = std::get_if<ScoreLine>(&step.action)) {
            if (frame.stores || !source.scores || !source.sender.allowed || !source.score_reply_available)
                return std::unexpected("An authorized score assignment is required.");
            const auto board = read_board(true);
            if (!board) return std::unexpected(board.error());
            const auto entities = resolver(frame);
            auto sender = selection(frame, score->text);
            sender.entities = &entities;
            auto request = parse_score_batch(score->text, sender);
            const auto* group = request ? std::get_if<ScoreWrites>(&*request) : nullptr;
            if (!group || group->entries.empty() || group->entries.size() > max_score_targets - score_writes ||
                group->entries.size() > StoredPlacement::max_targets - deferred_targets)
                return std::unexpected("Expected a bounded score assignment.");
            std::vector<ScoreKey> keys;
            std::int32_t value{};
            for (const auto& mutation : group->entries) {
                const auto* set = std::get_if<ScoreMutation::Set>(&mutation.write);
                if (!set || (!keys.empty() && set->value != value) || !(**board).objectives().contains(set->key.objective()))
                    return std::unexpected("Expected a direct score assignment to a known objective.");
                keys.push_back(set->key);
                value = set->value;
            }
            deferred_targets += keys.size();
            score_writes += keys.size();
            body.stores.push_back({false, std::move(keys), branch.open, value});
            deferred_scores = true;
        } else return std::unexpected("Expected a direct return, score set or literal storage edit.");
        body.return_only = body.stores.empty();
        if (!body.valid(frame.level)) return std::unexpected("Invalid placement branch or capacity.");
        return literal != nullptr;
    }

    std::expected<void, std::string> defer(const Placement& placement, const Frame& frame, bool top, bool fork) {
        if (!source.sender.allowed || report.placements.size() >= source.placement_reply_slots)
            return std::unexpected("Placement access or reply space is unavailable.");
        StoredPlacement body{frame.origin, frame.origin, placement.state, placement.fill, placement.spawner, {}};
        body.program = placement.program;
        if (!stored_position(placement.from, frame, body.from) || !stored_position(placement.to, frame, body.to) ||
            !body.volume() || body.work() > max_writes - report.writes)
            return std::unexpected("Invalid position or block limit exceeded.");
        return defer_operation(std::move(body), frame, top, fork);
    }

    std::expected<void, std::string> defer_operation(StoredPlacement body, const Frame& frame, bool top, bool fork) {
        using Receipt = CommandReport::Placement;
        if (auto ok = append_targets(body, frame.level, frame.stores); !ok) return ok;
        if (frame.forwarding) {
            for (const auto* scope = frame.invocation; scope; scope = scope->parent) {
                if (scope->needs_value)
                    return std::unexpected("Placement result required by a condition or aggregate.");
                if (auto ok = append_targets(body, frame.level, scope->stores); !ok) return ok;
            }
            frame.invocation->answer = FunctionExit{false, 0, report.placements.size() + 1};
        }
        body.return_only = body.stores.empty();
        if (!body.valid(frame.level)) return std::unexpected("Invalid placement result destinations.");
        const auto first = queue.next_admission();
        if (!first || first >= INT64_MAX - report.admissions)
            return std::unexpected("Command admission counter exhausted.");
        const auto mode = top ? Receipt::Mode::direct : fork ? Receipt::Mode::fork : Receipt::Mode::silent;
        if (top || fork) report.reply = CommandReport::Reply::stored_placement;
        const bool plain = body.operation ? std::holds_alternative<RandomAction>(*body.operation) ||
                                                std::holds_alternative<ScheduleFunction>(*body.operation) ||
                                                std::holds_alternative<ClearSchedule>(*body.operation)
                                          : body.actors.empty() && !body.summon && !body.loot;
        if (!plain) entities_stale = true;
        changes.emplace_back(Deferred{frame.level, report.placements.size()});
        report.writes += body.work();
        report.placements.push_back({first + report.admissions, std::move(body), mode, {}, frame.level});
        ++report.admissions;
        return {};
    }

    using Tag = protocol::nbt::Tag;
    using Failure = CommandReport::FunctionFailure;
    using Argument = std::expected<std::optional<Tag>, std::string>;

    Argument arguments(const Program& program, const DataRead& read, const Frame& frame, bool visible) {
        const auto fail = [&](std::string key, std::vector<std::string> details = {}) -> Argument {
            if (visible) report.function_failure = Failure{{}, std::move(key), std::move(details)};
            return std::optional<Tag>{};
        };
        const auto unavailable = [&](const std::string& message) -> Argument {
            if (inventory_error.key.empty()) return std::unexpected(message);
            auto key = std::string(inventory_error.key);
            inventory_error = {};
            return fail(std::move(key));
        };
        using Kind = DataTest::Kind;
        if (read.test.path.empty() && (read.test.kind == Kind::player || read.test.kind == Kind::entity)) {
            // Project only the fields actually requested. A partial player
            // image cannot stand in for an entire saved compound.
            std::set<std::string_view> names;
            const auto gather = [&](const Program& body) {
                for (const auto& step : body.steps) {
                    const auto* line = std::get_if<MacroLine>(&step.action);
                    if (!line) continue;
                    for (const auto slot : (*line)->slots) names.insert((*line)->name(slot));
                }
            };
            if (program.tag) {
                for (const auto& member : program.steps) gather(programs[std::get<std::size_t>(member.action)]);
            } else gather(program);
            if (names.empty()) names.insert("UUID");
            auto result = Tag::compound();
            auto test = read.test;
            for (const auto key : names) {
                if (key.empty()) return std::unexpected("A projected entity field requires a name.");
                test.path = {{nbt_path::Step::field, key.size(), std::string(key)}};
                auto root = read_root(test, read.pos, frame, nullptr);
                if (!root) return unavailable(root.error());
                if (const auto* value = root->find(key)) result.set(std::string(key), *value);
            }
            return result;
        }
        auto root = read_root(read.test, read.pos, frame, nullptr);
        if (!root) return unavailable(root.error());
        if (read.test.path.empty()) return std::move(*root);
        auto matches = nbt_path::select(std::move(*root), read.test.path);
        if (!matches) {
            if (!matches.error()) return std::unexpected("Function argument selection exceeded its budget.");
            return fail("arguments.nbtpath.nothing_found", {read.path.substr(0, matches.error())});
        }
        if (matches->size() != 1) return fail("commands.data.get.multiple");
        auto& value = matches->front();
        if (value.type() != protocol::nbt::TagType::compound) {
            constexpr std::array types{"END", "BYTE", "SHORT", "INT", "LONG", "FLOAT", "DOUBLE",
                                       "BYTE[]", "STRING", "LIST", "COMPOUND", "INT[]", "LONG[]"};
            return fail("commands.function.error.argument_not_compound", {types.at(static_cast<unsigned>(value.type()))});
        }
        return std::move(value);
    }

    // Resolve the complete body before its first instruction. A malformed
    // substitution fails only this call. Resource and authority errors
    // still reject the complete admission.
    using Expanded = std::vector<std::pair<std::size_t, std::string>>;
    std::expected<bool, std::string> prepare(const Program& body, const Tag* input, bool visible,
                                             std::vector<const Step*>& lines, Expanded* texts = nullptr) {
        const auto fail = [&](std::string key, std::vector<std::string> details = {}) {
            if (visible) {
                details.insert(details.begin(), body.name);
                report.function_failure = Failure{body.name, std::move(key), std::move(details)};
            }
            return false;
        };
        if (visible) report.expanded_function = true;
        if (!input) return fail("commands.function.error.missing_arguments");
        function_macro::Bindings bound(macro_budget, source.bundle.protocol == 772);
        if (!bound.bind(*input)) return std::unexpected("Function argument limit exceeded.");
        lines.reserve(body.steps.size());
        for (const auto& step : body.steps) {
            const auto* placeholder = std::get_if<MacroLine>(&step.action);
            if (!placeholder) {
                lines.push_back(&step);
                continue;
            }
            auto command = bound.expand(**placeholder);
            if (!command) {
                using Error = function_macro::Error;
                const auto& error = command.error();
                if (error.kind == Error::limit) return std::unexpected("Macro expansion limit exceeded.");
                if (error.kind == Error::missing) return fail("commands.function.error.missing_argument", {error.name});
                return fail("commands.function.error.parse", {(*placeholder)->text, "Invalid argument text"});
            }
            auto words = command_words(*command);
            if (command->starts_with(' ') || command->starts_with('\t')) words.clear();
            auto parsed = parse_step(*command, words, source.bundle, ids, models, source.packs, source.components, nullptr, true);
            if (!parsed) {
                std::string message(parsed.error());
                if (command->starts_with("return ") && command->size() > 7 &&
                    std::string_view("-0123456789").find((*command)[7]) == std::string_view::npos)
                    message = "Expected integer at position 7: return <--[HERE]";
                if (words.empty() || words.front().starts_with('#'))
                    message = "Unknown or incomplete command, see below for error at position 0: <--[HERE]";
                if (command->size() > 4096) return std::unexpected("Expanded diagnostic limit exceeded.");
                return fail("commands.function.error.parse", {std::move(*command), std::move(message)});
            }
            if (texts) texts->emplace_back(static_cast<std::size_t>(&step - body.steps.data()), std::move(*command));
            else lines.push_back(&instantiated.emplace_back(std::move(*parsed)));
        }
        return true;
    }

    // Hands a call to the interpreter. False for one that cannot start.
    std::expected<bool, std::string> split(const Program& program, const Frame& frame, const Tag* input, bool visible) {
        CallFrame from{origin(frame), frame.level, frame.rotation, frame.eyes, frame.entity};
        if (frame.actor) from.executor = EntityTarget{frame.actor->dimension, {}, {frame.actor->key.hi, frame.actor->key.lo}};
        CommandReport::Call call{.members = {}, .start = std::move(from), .forwards = frame.forwarding};
        const auto add = [&](const Program& body) -> std::expected<bool, std::string> {
            if (!body.error.empty()) return false;
            auto& member = call.members.emplace_back(body.name, &body.lines);
            if (!body.macro) return true;
            auto texts = std::make_shared<Expanded>();
            std::vector<const Step*> lines;
            auto ready = prepare(body, input, visible, lines, texts.get());
            if (!ready || !*ready) {
                call.members.pop_back();
                return ready;
            }
            member.expanded = std::move(texts);
            return true;
        };
        if (visible && program.tag)
            for (const auto& step : program.steps) report.scheduled.push_back(programs[std::get<std::size_t>(step.action)].name);
        else if (visible) report.scheduled.push_back(program.name);
        if (!program.tag) {
            auto ready = add(program);
            if (!ready || !*ready) return ready;
        } else
            for (const auto& step : program.steps) {
                auto ready = add(programs[std::get<std::size_t>(step.action)]);
                if (!ready) return ready;
                if (*ready) continue;
                if (call.members.empty()) return false;
                call.incomplete = true;
                break;
            }
        if (frame.stores) {
            auto receipt = std::make_shared<Suspension>();
            receipt->step = root;
            receipt->stored = stored;
            auto& saved = receipt->sources.emplace_back(frame);
            saved.invocation = nullptr;
            saved.actor = nullptr;
            call.receipt = std::move(receipt);
        }
        report.calls.push_back(std::move(call));
        return true;
    }

    // Keep the caller's result callbacks out of ordinary function lines.
    // They receive only explicit returns. A tag used as a condition or
    // forwarded by "return run" stops at its first such return.
    std::expected<std::optional<FunctionExit>, std::string> invoke(
            const Program& program, const Frame& caller, bool condition, bool visible, const Tag* input = nullptr) {
        if (!program.error.empty()) return std::unexpected("Function is unavailable.");
        if (call_depth >= 64) return std::unexpected("Function invocation depth exceeded.");
        struct Scope {
            std::size_t& depth;
            ~Scope() { --depth; }
        } scope_depth{++call_depth};
        bool failed{};
        const bool first = condition || caller.forwarding;
        const bool aggregate = program.tag && program.steps.size() > 1 && !first;
        std::optional<FunctionExit> result;
        const auto member = [&](const Program& body) -> std::expected<void, std::string> {
            if (visible && !program.tag) report.scheduled.push_back(body.name);
            std::vector<const Step*> lines;
            if (body.macro) {
                if (!source.sender.allowed) return std::unexpected("An authorized function source is required.");
                auto ready = prepare(body, input, visible, lines);
                if (!ready) return std::unexpected(ready.error());
                if (!*ready) {
                    failed = true;
                    result = FunctionExit{false, 0, 0, true};
                    return {};
                }
            }
            Invocation scope{{}, condition ? 0 : caller.stores,
                             !condition && caller.forwarding ? caller.invocation : nullptr,
                             aggregate && caller.stores != 0};
            // A straight-line body of live placements has no deferred
            // writes. Each placement and the final return see the changes
            // made by the preceding one.
            scope.placements_only = source.live && caller.invocation == root_invocation && !condition &&
                !program.tag && !body.macro && std::ranges::all_of(body.steps, [](const Step& step) {
                    const auto* op = std::get_if<std::shared_ptr<const OperationLine>>(&step.action);
                    return op && (*op)->placement && (step.modifiers.empty() ||
                        (step.modifiers.size() == 1 && std::holds_alternative<ReturnRun>(step.modifiers.front())));
                });
            // Stage the criteria together only for a direct call by the
            // player receiving them. No other command can read halfway.
            scope.grants_only = source.spoken && source.permission >= 2 && caller.invocation == root_invocation &&
                !condition && !caller.stores && !caller.forwarding && !caller.entity &&
                (!caller.actor || caller.actor == this->caller()) && !program.tag && !body.macro &&
                std::ranges::all_of(body.steps, [](const Step& step) {
                    const auto* read = std::get_if<SessionRead>(&step.action);
                    return read && read->grant_criterion;
                });
            Frame frame = caller;
            frame.stores = 0;
            frame.forwarding = false;
            frame.invocation = &scope;
            for (std::size_t i = 0; i < body.steps.size(); ++i) {
                const auto& child = body.macro ? *lines[i] : body.steps[i];
                if (scope.branch) {
                    if (++report.steps > step_limit) return std::unexpected("Command chain limit exceeded.");
                    if (!child.modifiers.empty()) return std::unexpected("Pending placement requires a straight-line tail.");
                    for (auto when : {StoreWhen::changed, StoreWhen::unchanged}) {
                        if (scope.branch->open != StoreWhen::always && scope.branch->open != when) continue;
                        auto returned = compile_branch(child, frame, {scope.branch->receipt, when});
                        if (!returned) return std::unexpected(returned.error());
                        if (*returned) scope.answer = FunctionExit{false, 0, scope.branch->receipt};
                    }
                } else if (auto ok = collect(child, frame, false); !ok) return ok;
                if (scope.answer || cut) break;
            }
            if (scope.branch) scope.answer = FunctionExit{false, 0, scope.branch->receipt};
            if (!scope.answer || scope.answer->failed_call) return {};
            const auto value = *scope.answer;
            if (visible && value.pending) report.placements.at(value.pending - 1).function.name = body.name;
            if (visible && !value.pending)
                report.returns.push_back({body.name, value.success, value.value});
            if (aggregate) {
                // The tag succeeds once any member has returned, even if
                // all members returned fail. Sum as a wrapping signed int.
                const auto sum = std::uint32_t(result ? result->value : 0) + std::uint32_t(value.value);
                result = FunctionExit{true, std::bit_cast<std::int32_t>(sum)};
            } else result = value;
            return {};
        };
        if (!program.tag) {
            if (auto ok = member(program); !ok) return std::unexpected(ok.error());
        } else {
            if (program.steps.empty()) return FunctionExit{false, 0, 0, true};
            if (visible)
                for (const auto& step : program.steps)
                    report.scheduled.push_back(programs[std::get<std::size_t>(step.action)].name);
            for (const auto& step : program.steps) {
                if (++report.steps > step_limit) return std::unexpected("Command chain limit exceeded.");
                const auto id = std::get<std::size_t>(step.action);
                if (auto ok = member(programs[id]); !ok) return std::unexpected(ok.error());
                if (failed || cut || (first && result)) break;
            }
        }
        return result;
    }

    using Inventories = std::map<PlayerKey, gameplay::PlayerInventory>;
    Inventories player_inventories{};

    std::expected<std::vector<const CommandPlayer*>, std::string>
    player_group(const Frame& frame, std::string_view token) {
        if (token.starts_with('@')) {
            if (frame.entity && self_selector(token)) return std::vector<const CommandPlayer*>{};
            auto selected = selection_group(frame, token, SelectorReadiness::settled);
            if (!selected) return std::unexpected(std::string(selected.error()));
            return std::move(*selected);
        }
        const std::span<const CommandPlayer> players = projected_roster ?
            std::span<const CommandPlayer>(*projected_roster) : source.sender.online;
        if (auto* player = command_player_named(token, players))
            return std::vector<const CommandPlayer*>{player};
        return std::vector<const CommandPlayer*>{};
    }

    std::expected<gameplay::PlayerInventory*, std::string>
    inventory_for(const CommandPlayer& player) {
        // Charge both the live queue scan and the slot walk, including
        // queries that produce no admissions.
        constexpr auto slots = 43u;
        if (slots > max_source_modifiers - inventory_work ||
            queue.size() > max_source_modifiers - inventory_work - slots)
            return std::unexpected("Too much inventory work.");
        inventory_work += slots + queue.size();
        if (removed_players.contains(player.key) || deferred_grants.contains(player.key))
            return std::unexpected("Player inventory is unavailable.");
        if (auto it = player_inventories.find(player.key); it != player_inventories.end()) return &it->second;
        gameplay::PlayerInventory live;
        if (!source.open_inventory || !source.open_inventory(player.key, live) ||
            !live.avatar)
            return std::unexpected("Player inventory is unavailable.");
        const auto& avatar = *live.avatar;
        if (avatar.dimension != player.dimension || avatar.held > 8 || avatar.living.dead ||
            avatar.living.health <= 0 || avatar.awaiting_credits || avatar.sleeping_at)
            return std::unexpected("Player inventory is not ready.");
        auto [it, added] = player_inventories.try_emplace(player.key, std::move(live));
        if (added && projected_roster) it->second.avatar->game_mode = projected_player(player.key)->game_mode;
        return &it->second;
    }

    bool queue_body(DimensionId level, CommandBody body) {
        if (report.writes >= max_writes || !queue.can_admit(report.admissions + 1)) return false;
        changes.emplace_back(Spawn{level, std::make_shared<const CommandBody>(std::move(body))});
        ++report.admissions;
        ++report.writes;
        return true;
    }

    std::size_t slot_writes{};
    // Why the last inventory position named no slot, when a player is told.
    std::optional<CommandFailure> slot_refusal{};

    // Materialise table contents once. A later source, destination or
    // inventory condition in this invocation observes the same image.
    std::expected<ContainerSlot, std::string> projected_slot(
        const Frame& frame, std::span<const std::string_view> where, int slot, bool destination) {
        Position pos;
        auto at = frame.origin;
        if (!current) current = readable(source, queue);
        constexpr auto work = gameplay::container_size(gameplay::BlockType::chest);
        if (!*current || report.writes != slot_writes + block_data_writes ||
            work > max_source_modifiers - inventory_work || where.size() != 3 ||
            !pos.parse(where, source.bundle, true) || (pos.relative_axes() & frame.uncertain) || !resolve(pos, frame, at))
            return std::unexpected("Inventory position is unavailable.");
        inventory_work += work;
        auto box = container(source.engine, frame.level, at, destination);
        if (!box) {
            const auto& error = box.error();
            if (error.key.empty()) return std::unexpected("Unknown inventory.");
            slot_refusal = CommandFailure{std::string(error.key)};
            if (error.position) slot_refusal->arguments = {error.position->x, error.position->y, error.position->z};
            return std::unexpected(std::string(error.key));
        }
        if (slot < 0 || !std::cmp_less(slot, box->slots.size())) {
            slot_refusal = CommandFailure{destination ? "commands.item.target.no_such_slot" : "commands.item.source.no_such_slot", {slot}};
            return std::unexpected("Unknown slot.");
        }
        project_opening(*box, frame.level, at);
        if (box->loot) {
            if (!reveal(source, *box, revealed))
                return std::unexpected("The sealed inventory needs its loot table.");
            if (!destination) {
                changes.emplace_back(Opening{frame.level, ResolveLoot{at, box->loot.seed}});
                ++report.admissions;
            }
        }
        auto [it, fresh] = opened.try_emplace({frame.level, at}, std::move(box->slots));
        return ContainerSlot{at, it->second[slot], {}};
    }

    // What a slot write is computed from, or nothing when the log should not
    // hold more large stacks for this call.
    std::size_t read_bytes{};
    std::optional<SlotRead> slot_read(PlayerKey key, std::uint8_t slot, const ItemStack& stack) {
        const auto bytes = stack.components.value_bytes();
        if (source.bundle.rules->id != portal_rules || bytes > (4u << 20) - read_bytes) return {};
        read_bytes += bytes;
        return SlotRead{key, slot, stack.empty() ? ItemStack{} : stack};
    }

    std::optional<ItemStack> modified(const gameplay::ItemModifier& program, const Frame& frame, const ItemStack& stack) {
        gameplay::RewardContext context;
        context.day_time = day_time;
        context.dimension = frame.level;
        context.position = block_of(origin(frame));
        if (const auto* actor = frame.actor ? frame.actor : caller(); actor && !frame.entity) {
            context.subject.type = "minecraft:player";
            context.subject.player = actor->key;
            context.subject.holder = actor->name;
        }
        bool unavailable{};
        if (source.scores) context.queries.score = [&](std::string_view holder, std::string_view objective)
            -> std::optional<std::int32_t> {
            const auto board = read_board();
            if (!board) {
                unavailable = true;
                return {};
            }
            const auto value = (*board)->get({holder, objective});
            return value ? std::optional{*value} : std::nullopt;
        };
        context.queries.text = [&](gameplay::RewardSource role, std::span<const std::byte> text) -> std::optional<std::vector<std::byte>> {
            const auto* tables = protocol::ContentTables::for_protocol(source.bundle.protocol);
            // A command knows no attacker: the text stays as it is written.
            if (role != gameplay::RewardSource::subject) return std::vector<std::byte>(text.begin(), text.end());
            if (!tables) return {};
            protocol::Reader in(text);
            const auto form = protocol::nbt::read_network(in);
            if (!form) return {};
            const auto shown = text::resolve(*form, text_source(frame), *tables);
            if (!shown) return {};
            protocol::Writer out;
            protocol::nbt::write_network(out, *shown);
            return std::vector<std::byte>(out.bytes().begin(), out.bytes().end());
        };
        auto result = modify_stack(source, program, std::move(context), stack);
        if (unavailable) return {};
        return result;
    }

    // Several targets are only counted when each keeps its own result.
    bool modified_reply(const ItemStack& stack, const CommandPlayer* player, BlockPos pos = {},
                        std::size_t several = 0, bool counted = false) {
        if (!source.spoken) return true;
        const auto modern = source.bundle.protocol == 772;
        auto fields = Tag::list(protocol::nbt::TagType::compound);
        const auto* tables = protocol::ContentTables::for_protocol(source.bundle.protocol);
        if (several) {
            std::vector<Tag> named{Tag::int_(static_cast<std::int32_t>(several))};
            if (!counted) named.push_back(view::stack_label(stack, modern, *tables, source.summon_wire));
            auto reply = view::command_feedback::typed_arguments("commands.item.entity.set.success.multiple", std::move(named), modern);
            if (!feedback_budget.spend(reply)) return false;
            report.feedback.push_back(std::move(reply));
            return true;
        }
        if (player) {
            fields.push(view::player_label(source.scores, {player->key.hi, player->key.lo}, std::string(player->name), modern));
        } else {
            for (const auto n : {pos.x, pos.y, pos.z}) {
                auto arg = Tag::compound();
                arg.set("", Tag::int_(n));
                fields.push(std::move(arg));
            }
        }
        fields.push(view::stack_label(stack, modern, *tables, source.summon_wire));
        auto reply = view::command_feedback::translated(
            player ? "commands.item.entity.set.success.single" : "commands.item.block.set.success", std::move(fields));
        if (!feedback_budget.spend(reply)) return false;
        report.feedback.push_back(std::move(reply));
        return true;
    }

    std::expected<void, std::string> replace_action(const InventoryLine& line, const Frame& frame, bool top) {
        const auto args = command_words(line.text);
        const auto& access = source.inventory_access;
        if (!access.replace) return std::unexpected("Item replacement is unavailable.");
        const auto request = view::replacement_line(line.text, args, *source.summon_wire,
                                                     access.read_container, access.write_container);
        if (!request) return std::unexpected("Invalid replacement item or slot.");
        std::shared_ptr<const gameplay::ItemModifier> modifier;
        if (!request->modifier.empty()) {
            modifier = modifier_argument(source, request->modifier);
            if (!modifier) {
                if (source.item_error)
                    source.item_error->failure = modifier_failure(
                        line.text, static_cast<std::size_t>(request->modifier.data() - line.text.data()), source.bundle.protocol == 772);
                if (source.item_error && source.item_error->failure && source.item_error->failure->cursor)
                    *source.item_error->failure->cursor += line.at;
                return std::unexpected("Unknown or invalid item modifier.");
            }
        }
        // A position without the slot is an answer, not a broken command.
        const auto unusable = [&](const std::string& error) -> std::expected<void, std::string> {
            if (!slot_refusal || !source.spoken) return std::unexpected(error);
            const auto why = *std::exchange(slot_refusal, std::nullopt);
            return refuse(why, frame, top, false);
        };
        if (top) report.reply = Reply::group;
        auto stack = request->stack;
        std::optional<SlotRead> read;
        if (!request->block.empty()) {
            auto copied = projected_slot(frame, request->block, request->origin.number, false);
            if (!copied) return unusable(copied.error());
            stack = std::move(copied->stack);
        } else if (!request->source.empty()) {
            const auto chosen = everyone(frame, request->source);
            if (!chosen) return std::unexpected(chosen.error());
            if (chosen->size() != 1) {
                if (chosen->empty() && source.spoken) return refuse({"argument.entity.notfound.entity"}, frame, top, false);
                return deliver(frame, false, 0);
            }
            if (const auto& who = chosen->front(); who.id.value) {
                const auto body = source.engine.entity(who.dimension, who.id);
                const auto value = body && body->uuid == who.uuid ? gameplay::actor_item(*body, request->origin.number) : std::nullopt;
                if (!value) return deliver(frame, false, 0);
                stack = *value;
            } else {
                const auto* player = roster_player(who.uuid);
                if (!player) return deliver(frame, false, 0);
                auto from = inventory_for(*player);
                if (!from) return std::unexpected(from.error());
                const auto* value = request->origin.read(**from, (*from)->avatar->held);
                if (!value) return deliver(frame, false, 0);
                stack = *value;
                read = slot_read(player->key, *request->origin.index((*from)->avatar->held), stack);
                if (source.bundle.rules->id == portal_rules && !read) return std::unexpected("Too many large items.");
            }
        }
        if (stack.empty()) stack = {};
        if (modifier && request->changes_copy) {
            auto value = modified(*modifier, frame, stack);
            if (!value) return std::unexpected("Cannot modify this copied stack.");
            stack = std::move(*value);
            modifier = nullptr;
        }
        const auto slot = request->destination;
        if (!request->target.empty()) {
            auto dest = projected_slot(frame, request->target, slot.number, true);
            if (!dest) return unusable(dest.error());
            if (modifier) {
                auto value = modified(*modifier, frame, dest->stack);
                if (!value) return std::unexpected("Cannot modify this container slot.");
                stack = std::move(*value);
            }
            if (top && !modified_reply(stack, nullptr, dest->position)) return std::unexpected("Item reply too large.");
            // A bookshelf reports the proposed stack but keeps its book
            // if the result is outside the bookshelf_books tag.
            const auto state = source.engine.block(frame.level, dest->position);
            if (state && state->is(gameplay::BlockType::chiseled_bookshelf) && !stack.empty()) {
                if (!source.inventory_data || source.inventory_data->bookshelf_books.empty())
                    return std::unexpected("The bookshelf needs its book tag.");
                if (!std::ranges::binary_search(source.inventory_data->bookshelf_books, stack.item))
                    return deliver(frame, true, 1);
            }
            if (!queue_body(frame.level, InsertItem{dest->position, static_cast<std::uint8_t>(slot.number), stack, true, read}))
                return std::unexpected("Too many container changes.");
            opened.at({frame.level, dest->position})[slot.number] = std::move(stack);
            ++slot_writes;
            return deliver(frame, true, 1);
        }
        const auto everybody = everyone(frame, args[3]);
        if (!everybody) return std::unexpected(everybody.error());
        SetActorItem op{{}, static_cast<std::uint16_t>(slot.number), stack};
        const auto no_changes = [&] {
            return source.spoken ? refuse({"commands.item.target.no_changes", {slot.number}}, frame, top, false) : deliver(frame, false, 0);
        };
        for (const auto& who : *everybody)
            if (who.id.value) op.targets.push_back({who.id, who.uuid.high, who.uuid.low, who.dimension});
        if (!op.targets.empty()) {
            if (slot.number < 0) return std::unexpected("A player menu slot requires a player.");
            if (!source.allow_operations) return std::unexpected("An authorized world operation source is required.");
            if (op.targets.size() != everybody->size()) return std::unexpected("Players and other entities need separate item commands.");
            if (modifier) {
                // SetActorItem carries one resulting stack for all targets.
                std::optional<ItemStack> common;
                std::vector<BoundActor> owners;
                for (std::size_t i = 0; i < everybody->size(); ++i) {
                    const auto& who = (*everybody)[i];
                    const auto body = source.engine.entity(who.dimension, who.id);
                    if (!body || body->uuid != who.uuid) return std::unexpected("Cannot read this equipment slot.");
                    auto old = gameplay::actor_item(*body, slot.number);
                    if (!old) continue; // Others may have the slot.
                    owners.push_back(op.targets[i]);
                    auto value = modified(*modifier, frame, *old);
                    if (!value || (common && *common != *value)) return std::unexpected("Cannot modify these equipment slots together.");
                    common = std::move(value);
                }
                if (owners.empty()) return no_changes();
                op.targets = std::move(owners);
                op.stack = std::move(*common);
            }
            StoredPlacement job;
            job.from = job.to = block_of(origin(frame));
            job.operation = std::move(op);
            job.read = std::move(read);
            if (!valid_operation(*job.operation) || operation_work(*job.operation) > max_writes - report.writes)
                return std::unexpected("The item change exceeds the server's limits.");
            entities_stale = true;
            const auto index = report.placements.size();
            if (auto ok = defer_operation(std::move(job), frame, top, false); !ok) return ok;
            report.placements[index].modified = bool(modifier);
            return {};
        }
        if (everybody->empty() && source.spoken) return refuse({"argument.entity.notfound.entity"}, frame, top, false);
        // In 1.21.4 a player cannot wear body armour, but modifying the
        // empty slot still returns air, just as on the newer release.
        if (modifier && slot.number == 105 && source.bundle.protocol == 769 && everybody->size() == 1) {
            const auto* target = roster_player(everybody->front().uuid);
            if (target) {
                if (top && !modified_reply({}, target)) return std::unexpected("Item reply too large.");
                return deliver(frame, true, 1);
            }
        }
        if (modifier && !slot.index(0)) return no_changes();
        if (!modifier && (!slot.index(0) || !slot.allows(stack))) {
            if (top && source.spoken) {
                const bool modern = source.bundle.protocol == 772;
                auto reply = view::command_feedback::red_line(view::command_feedback::typed_arguments(
                    "commands.item.target.no_changed.known_item",
                    {view::stack_label(stack, modern, *protocol::ContentTables::for_protocol(source.bundle.protocol), source.summon_wire),
                     Tag::int_(slot.number)}, modern));
                if (!feedback_budget.spend(reply)) return std::unexpected("Item reply too large.");
                report.feedback.push_back(std::move(reply));
            }
            return deliver(frame, false, 0);
        }
        const auto targets = player_group(frame, args[3]);
        if (!targets) return std::unexpected(targets.error());
        for (const auto* target : *targets) {
            auto dest = inventory_for(*target);
            if (!dest) return std::unexpected(dest.error());
            auto& inv = **dest;
            const auto index = *slot.index(inv.avatar->held);
            if (modifier) {
                const auto* old = slot.read(inv, inv.avatar->held);
                if (!old) return std::unexpected("Cannot read this player slot.");
                auto value = modified(*modifier, frame, *old);
                if (!value || !slot.allows(*value)) return std::unexpected("Cannot modify this player slot.");
                read = slot_read(target->key, index, *old);
                if (!read) return std::unexpected("Too many large items.");
                stack = std::move(*value);
            }
            if (top && targets->size() == 1 && !modified_reply(stack, target)) return std::unexpected("Item reply too large.");
            const bool ender = index >= ender_first && index < ender_first + ender_slots;
            const bool guarded = source.bundle.rules->id == portal_rules;
            if (!queue_body(target->dimension, SetPlayerSlot{target->key, index, stack, slot.extra, ender, guarded, read}))
                return std::unexpected("Too many slot changes.");
            if (ender) inv.ender[index - ender_first] = stack;
            else if (slot.extra) inv.extra_equipment[index - extra_equipment_first] = stack;
            else if (index == player_slots) inv.cursor = stack;
            else inv.slots[index] = stack;
            ++slot_writes;
        }
        if (top && targets->size() > 1 && !modified_reply(stack, nullptr, {}, targets->size(), bool(modifier)))
            return std::unexpected("Item reply too large.");
        // Replacement succeeds even when the target already held the same stack.
        return deliver(frame, !targets->empty(), static_cast<std::int32_t>(targets->size()));
    }
    std::set<PlayerKey> deferred_grants{};

    std::expected<void, std::string> loot_action(const LootLine& line, const Frame& frame, bool top, bool fork) {
        if (!authorized_actor() || !source.inventory_access.loot || frame.uncertain ||
            report.placements.size() >= source.placement_reply_slots || report.writes >= max_writes)
            return std::unexpected("Loot needs an authorized, settled frame.");
        StoredPlacement body{};
        body.from = body.to = block_of(origin(frame));
        auto& grant = body.loot.emplace();
        grant.mode = line.mode;
        const auto* actor = frame.actor ? frame.actor : caller();
        if (line.mine || line.mode == LootGrant::Mode::replace_entity) {
            if (frame.entity) grant.executor = BoundActor{frame.entity->id, frame.entity->uuid.high,
                                                         frame.entity->uuid.low, frame.entity->dimension};
            else if (actor) grant.executor = BoundActor{{}, actor->key.hi, actor->key.lo, actor->dimension};
        } else if (actor && !frame.entity) grant.source = actor->key;
        if (line.own) {
            if (!source.live) {
                if (source.item_error) source.item_error->live = true;
                return std::unexpected("This loot table needs the running world.");
            }
            static const data::DataPacks none;
            if (!source.inventory_data || !source.summon_wire) return std::unexpected("Loot needs the data of the world.");
            auto table = compile_loot_table(*line.own, *source.inventory_data, source.packs ? *source.packs : none,
                                            *protocol::ContentTables::for_protocol(source.bundle.protocol),
                                            *protocol::ComponentCodec::for_protocol(source.bundle.schema.component_schema),
                                            source.summon_wire->component_context());
            if (!table) return std::unexpected("Circuit cannot use this loot table.");
            grant.own = std::move(table);
        }
        if (!line.table.empty()) {
            if (!source.inventory_data || !source.inventory_data->reward_tables.contains(line.table))
                return std::unexpected("Unknown loot table.");
            grant.tables.push_back(line.table);
        }
        if (line.mode == LootGrant::Mode::replace_entity) {
            if (source.sender.online.size() > max_source_modifiers - inventory_work)
                return std::unexpected("Too many loot targets.");
            inventory_work += source.sender.online.size();
            const auto targets = everyone(frame, line.player);
            if (!targets) return std::unexpected(targets.error());
            if (targets->empty()) return refuse({"argument.entity.notfound.entity"}, frame, top, fork);
            auto& slots = grant.slots.emplace();
            slots.first = line.first;
            slots.count = line.count;
            for (const auto& who : *targets) {
                if (!who.id.value) return std::unexpected("Player loot replacement is unavailable.");
                slots.targets.push_back({who.id, who.uuid.high, who.uuid.low, who.dimension});
            }
            if (body.work() > max_writes - report.writes) return std::unexpected("Too many loot slots.");
        } else if (line.mode == LootGrant::Mode::give) {
            if (source.sender.online.size() > max_source_modifiers - inventory_work)
                return std::unexpected("Too many loot recipients.");
            inventory_work += source.sender.online.size();
            auto players = player_group(frame, line.player);
            if (!players) return std::unexpected(players.error());
            if (players->empty()) return deliver(frame, false, 0);
            for (const auto* target : *players) {
                if (target->dimension != frame.level) return std::unexpected("Loot recipient in another dimension.");
                grant.recipients.push_back(target->key);
                deferred_grants.insert(target->key);
            }
        } else {
            const std::array<std::string_view, 3> axes{line.axes[0], line.axes[1], line.axes[2]};
            const bool local = axes[0].starts_with('^');
            const auto start = local ? anchor_point(frame) : std::optional{origin(frame)};
            if (!start || (local && !frame.rotation)) return std::unexpected("Missing loot anchor.");
            const auto [yaw, pitch] = frame.rotation.value_or(Angles{});
            auto point = view::command_point(axes, *start, yaw, pitch, line.mode == LootGrant::Mode::spawn);
            if (!point) return std::unexpected("Invalid loot destination.");
            grant.destination = *point;
            if (line.mine) {
                auto& mine = grant.mine.emplace();
                mine.pos = body.from;
                if (!stored_position(*line.mine, frame, mine.pos)) return std::unexpected("Invalid loot source.");
                mine.tool = {gameplay::items::diamond_pickaxe, 1};
            }
        }
        return defer_operation(std::move(body), frame, top, fork);
    }

    bool title_reply(std::string_view text, const Frame& frame, std::int32_t count) {
        const auto words = command_words(text);
        if (words.size() < 3) return true;
        const bool modern = source.bundle.protocol == 772;
        const auto verb = std::string(words[2]);
        std::string key = "commands.title.";
        key += verb == "clear" ? "cleared" : verb == "reset" || verb == "times" ? verb : "show." + verb;
        auto who = Tag::int_(count);
        if (count == 1) {
            const auto players = player_group(frame, words[1]);
            if (!players || players->empty()) return true;
            const auto& one = *players->front();
            who = view::player_label(source.scores, {one.key.hi, one.key.lo}, std::string(one.name), modern);
        }
        auto reply = view::command_feedback::typed_arguments(key + (count == 1 ? ".single" : ".multiple"), {std::move(who)}, modern);
        if (!feedback_budget.spend(reply)) return false;
        report.feedback.push_back(std::move(reply));
        return true;
    }

    std::expected<void, std::string> inventory_action(const InventoryLine& line, const Frame& frame, bool top, bool fork) {
        if (!authorized_actor() || !source.summon_wire || !source.open_inventory ||
            source.sender.online.size() > max_source_modifiers - inventory_work)
            return std::unexpected("Inventory changes need a settled player list.");
        inventory_work += source.sender.online.size();
        if (line.text.starts_with("item")) return replace_action(line, frame, top);
        const auto request = view::inventory_line(line.text, *source.summon_wire, source.packs);
        if (!request) return std::unexpected("Invalid item, predicate or count.");
        if (!(request->give ? source.inventory_access.give : source.inventory_access.clear))
            return std::unexpected("This inventory command is unavailable.");
        const auto args = command_words(line.text);
        const auto players = player_group(frame, args.size() > 1 ? args[1] : "@s");
        if (!players) return std::unexpected(players.error());
        const bool modern = source.bundle.protocol == 772, spoken = top && source.spoken && source.summon_wire;
        std::optional<Tag> given;
        if (request->give) {
            const auto most = 100 * (request->give->empty() ? 1 : gameplay::items::max_stack(*request->give));
            const bool excessive = request->count > most;
            if (spoken) {
                auto fields = Tag::list(protocol::nbt::TagType::compound);
                const auto field = [&](Tag value) {
                    auto entry = Tag::compound();
                    entry.set("", std::move(value));
                    fields.push(std::move(entry));
                };
                field(Tag::int_(excessive ? most : request->count));
                fields.push(view::stack_label(*request->give, modern, *protocol::ContentTables::for_protocol(source.bundle.protocol), source.summon_wire));
                if (!excessive && players->size() == 1)
                    fields.push(view::player_label(source.scores, {players->front()->key.hi, players->front()->key.lo},
                                                   std::string(players->front()->name), modern));
                else if (!excessive) field(Tag::int_(static_cast<std::int32_t>(players->size())));
                given = view::command_feedback::translated(excessive ? "commands.give.failed.toomanyitems" : "commands.give.success.single", std::move(fields));
                if (excessive) given = view::command_feedback::red_line(std::move(*given));
                if (players->empty()) return refuse({"argument.entity.notfound.player"}, frame, top, false);
                if (!feedback_budget.spend(*given)) return std::unexpected("Inventory reply too large.");
            } else if (excessive && !frame.capturing()) return std::unexpected("Invalid item, predicate or count.");
            if (excessive) {
                if (given) report.feedback.push_back(std::move(*given));
                if (top) report.reply = Reply::group;
                return deliver(frame, false, 0);
            }
        }
        std::int32_t total{};
        for (const auto* player : *players) {
            const auto opened = inventory_for(*player);
            if (!opened) return std::unexpected(opened.error());
            auto& inv = **opened;
            if (request->give) {
                ++total;
                if (request->give->empty()) continue;
                const int limit = gameplay::items::max_stack(*request->give);
                const auto portions = static_cast<std::size_t>((request->count + limit - 1) / limit);
                if (portions > (max_source_modifiers - inventory_work) / 37)
                    return std::unexpected("Too many item grants.");
                inventory_work += portions * 37;
                const auto seed = gameplay::Rng::derive_seed({static_cast<std::uint64_t>(source.engine.time()),
                    player->key.hi, player->key.lo, queue.next_admission() + report.admissions});
                if (!queue_body(player->dimension, PlayerGive{player->key, *request->give,
                    static_cast<std::uint16_t>(request->count), seed, player->pose == 5}))
                    return std::unexpected("Too many item grants.");
                ++slot_writes;
                for (int left = request->count; left > 0; left -= limit) {
                    auto part = *request->give;
                    part.count = static_cast<std::uint8_t>(std::min(left, limit));
                    if (!gameplay::player::insert(inv, std::move(part), hotbar_first + inv.avatar->held).empty())
                        break;
                }
                continue;
            }
            // The limit starts again for each player. Zero only counts.
            int remaining = request->count;
            for (const auto index : view::cleared_slots(source.bundle.protocol == 772, source.bundle.rules->id == portal_rules)) {
                auto& stack = view::cleared_stack(inv, index);
                if (stack.empty() || !request->filter.matches(stack)) continue;
                if (!request->count) {
                    total += stack.count;
                    continue;
                }
                const auto take = std::min<int>(remaining, stack.count);
                auto read = slot_read(player->key, index, stack);
                if (stack.count == take) stack = {};
                else stack.count -= take;
                if (!queue_body(player->dimension, SetPlayerSlot{player->key, index, stack, index >= extra_equipment_first, false,
                                source.bundle.rules->id == portal_rules, std::move(read)}))
                    return std::unexpected("Too many inventory changes.");
                ++slot_writes;
                total += take;
                remaining -= take;
                if (!remaining) break;
            }
        }
        if ((top || fork) && source.spoken && request->give && !players->empty()) {
            const bool modern = source.bundle.protocol == 772;
            const auto& first = *players->front();
            auto reply = view::command_feedback::typed_arguments("commands.give.success.single",
                {Tag::int_(request->count),
                 view::stack_label(*request->give, modern, *protocol::ContentTables::for_protocol(source.bundle.protocol), source.summon_wire),
                 players->size() == 1 ? view::player_label(source.scores, {first.key.hi, first.key.lo}, std::string(first.name), modern)
                                      : Tag::int_(static_cast<std::int32_t>(players->size()))}, modern);
            if (!feedback_budget.spend(reply)) return std::unexpected("Inventory reply too large.");
            report.feedback.push_back(std::move(reply));
        }
        if (top && source.spoken && !request->give && players->size() == 1) {
            const auto& target = *players->front();
            if (!total) return refuse({"clear.failed.single", {std::string(target.name)}}, frame, top, false);
            auto reply = view::command_feedback::typed_arguments(
                request->count ? "commands.clear.success.single" : "commands.clear.test.single",
                {Tag::int_(total), view::player_label(source.scores, {target.key.hi, target.key.lo},
                                                       std::string(target.name), modern)}, modern);
            if (!feedback_budget.spend(reply)) return std::unexpected("Inventory reply too large.");
            report.feedback.push_back(std::move(reply));
        }
        if (given) report.feedback.push_back(std::move(*given));
        if (top) report.reply = Reply::group;
        return deliver(frame, total > 0, total);
    }
    std::optional<std::vector<CommandPlayer>> projected_roster{};
    std::map<PlayerKey, std::size_t> roster_index{};
    CommandPlayer* projected_player(PlayerKey key) {
        if (!projected_roster) {
            const auto roster = source.sender.online;
            projected_roster.emplace(roster.begin(), roster.end());
            for (std::size_t i = 0; i < roster.size(); ++i) roster_index.emplace(roster[i].key, i);
        }
        const auto found = roster_index.find(key);
        return found == roster_index.end() ? nullptr : &(*projected_roster)[found->second];
    }

    std::set<PlayerKey> removed_players{};

    std::expected<void, std::string> status_action(const StatusLine& line, const Frame& frame, bool top, bool fork) {
        const auto* mode = std::get_if<PlayerMode>(&line.change);
        const auto* effect = std::get_if<PlayerEffect>(&line.change);
        const bool allowed = mode ? source.allow_modes : effect ? source.allow_effects : source.allow_kill;
        if (!authorized_actor() || !allowed || source.sender.online.size() > max_source_modifiers - inventory_work)
            return std::unexpected("An authorized player command is required.");
        inventory_work += source.sender.online.size();
        if (top) report.reply = Reply::group;
        const auto say = [&](std::span<const EntityTarget> chosen) {
            if (mode || !source.spoken || (!top && !fork)) return;
            report.statements.push_back(effect ? action_reply::affected(chosen, effect->duration != 0,
                    line.clear_all ? std::nullopt : std::optional{effect->id}, effect->duration)
                                               : action_reply::killed(chosen));
        };
        if (!mode && actor_target(frame, line.token)) {
            auto selected = actor_group(frame, line.token);
            if (!selected) return std::unexpected(selected.error());
            if (selected->empty() && source.spoken) return refuse({"argument.entity.notfound.entity"}, frame, top, fork);
            if (selected->empty()) return deliver(frame, false, 0);
            if (selected->size() > StoredPlacement::max_targets || selected->size() > max_writes - report.writes)
                return std::unexpected("Too many selected actors.");
            StoredPlacement job;
            job.from = job.to = block_of(origin(frame));
            if (effect)
                job.effect = ActorEffect{line.clear_all ? ActorEffect::clear_all : effect->id,
                                         static_cast<std::uint8_t>(effect->amplifier), effect->duration, effect->hidden};
            job.actors.reserve(selected->size());
            for (const auto& ref : *selected) {
                if (!effect && !ref.id.value && !removed_players.emplace(PlayerKey{ref.uuid.high, ref.uuid.low}).second)
                    return std::unexpected("Player is no longer available.");
                job.actors.push_back({ref.id, ref.uuid.high, ref.uuid.low, ref.dimension});
            }
            return defer_operation(std::move(job), frame, top, fork);
        }
        auto targets = player_group(frame, line.token);
        if (!targets) return std::unexpected(targets.error());
        if (targets->empty() && source.spoken)
            return refuse({mode ? "argument.entity.notfound.player" : "argument.entity.notfound.entity"}, frame, top, fork);
        if (targets->empty()) return deliver(frame, false, 0);
        const auto chosen = identities(*targets);
        int changed{};
        for (const auto* player : *targets) {
            auto opened = inventory_for(*player);
            if (!opened) return std::unexpected(opened.error());
            auto& avatar = *(*opened)->avatar;
            if (mode) {
                if (avatar.game_mode == mode->mode) continue;
                auto op = *mode;
                op.player = player->key;
                if (!queue_body(player->dimension, op)) return std::unexpected("Too many game mode changes.");
                report.modes.push_back(op);
                ++slot_writes;
                avatar.game_mode = mode->mode;
                projected_player(player->key)->game_mode = mode->mode;
                if (source.spoken && (top || fork)) {
                    const auto* self = frame.actor ? frame.actor : frame.entity ? nullptr : caller();
                    report.statements.push_back(action_reply::mode(identity(*player), self && self->key == player->key, mode->mode));
                }
                ++changed;
            } else if (effect) {
                auto& state = avatar.living;
                bool updated{};
                const auto stage = [&](std::uint8_t id) {
                    auto op = *effect;
                    op.player = player->key;
                    op.id = id;
                    if (!queue_body(player->dimension, op)) return false;
                    report.effects.push_back(op);
                    ++slot_writes;
                    // A weaker layer may be saved under the visible one
                    // even if this command reports no successful target.
                    if (!op.duration) updated |= gameplay::living::clear(state, id);
                    else updated |= gameplay::living::give(state, id, {op.amplifier, op.duration, op.ambient,
                                                                        !op.hidden, !op.hidden});
                    gameplay::living::finish_tick(state);
                    return true;
                };
                if (line.clear_all) {
                    while (!state.effects.empty())
                        if (!stage(state.effects.back().id)) return std::unexpected("Too many effect changes.");
                } else if (!stage(effect->id)) return std::unexpected("Too many effect changes.");
                changed += updated;
            } else {
                auto op = std::get<PlayerHurt>(line.change);
                op.player = player->key;
                if (!queue_body(player->dimension, op)) return std::unexpected("Too many player changes.");
                removed_players.insert(player->key);
                ++changed;
            }
        }
        if (changed) say(chosen);
        else if (effect && source.spoken)
            return refuse({effect->duration ? "commands.effect.give.failed" : line.clear_all ? "commands.effect.clear.everything.failed"
                                                                           : "commands.effect.clear.specific.failed"}, frame, top, fork);
        // Selecting players already in the requested mode is a
        // successful zero. An unchanged effect is a failure.
        return deliver(frame, mode || changed > 0, changed);
    }
    std::expected<void, std::string> experience_action(const ExperienceLine& line, const Frame& frame, bool top, bool fork) {
        if (!authorized_actor() || !source.allow_experience ||
            source.sender.online.size() > max_source_modifiers - inventory_work)
            return std::unexpected("A settled experience source is required.");
        inventory_work += source.sender.online.size();
        if (top) report.reply = Reply::group;
        auto targets = player_group(frame, line.target);
        if (!targets) return std::unexpected(targets.error());
        if (targets->empty() || (line.query && targets->size() != 1)) return deliver(frame, false, 0);
        int changed{};
        for (const auto* player : *targets) {
            auto opened = inventory_for(*player);
            if (!opened) return std::unexpected(opened.error());
            auto& inv = **opened;
            if (line.query) {
                auto amount = line.levels ? std::optional{inv.xp_level} : gameplay::experience::points_at_level(inv);
                if (!amount) return std::unexpected("Experience level is out of range.");
                if (source.spoken && (top || fork))
                    report.statements.push_back(action_reply::experience_read(identity(*player), line.levels, *amount));
                return deliver(frame, true, *amount);
            }
            ChangeExperience op{player->key, line.amount, line.levels, line.set};
            const auto next = gameplay::experience::command_balance(&inv, op);
            if (!next) {
                if (line.set && !line.levels) continue;
                return std::unexpected("Experience amount is out of range.");
            }
            if (!queue_body(player->dimension, op)) return std::unexpected("Too many experience changes.");
            ++slot_writes;
            next->apply(inv);
            if (!line.set && !line.levels) inv.profile.add_score(line.amount);
            projected_player(player->key)->xp_level = inv.xp_level;
            ++changed;
        }
        if (changed && source.spoken && (top || fork))
            report.statements.push_back(action_reply::experience(identities(*targets), line.set, line.levels, line.amount));
        // A points assignment may be invalid for only part of a group.
        return deliver(frame, changed != 0, changed ? static_cast<int>(targets->size()) : 0);
    }

    std::size_t transport_count{};

    std::expected<void, std::string> transport_action(const TransportLine& line, const Frame& frame, bool top, bool fork) {
        if (!authorized_actor() || !source.allow_transport || frame.uncertain)
            return std::unexpected("An authorized, settled movement source is required.");
        using Mode = PlayerTransport::Mode;
        if (top) report.reply = Reply::group;
        const auto input = command_words(line.text);
        const auto args = std::span(input);
        const bool turn = args.front() == "rotate";
        const bool destination = !turn && args.size() <= 3;
        const bool implicit = !turn && (args.size() == 2 || args.size() == 4);
        const auto chosen = everyone(frame, implicit ? "@s" : args[1]);
        if (!chosen) return std::unexpected(chosen.error());
        if (chosen->empty() && source.spoken) return refuse({"argument.entity.notfound.entity"}, frame, top, fork);
        std::vector<const CommandPlayer*> targets;
        std::vector<EntityTarget> bodies;
        for (const auto& target : *chosen) {
            if (target.id.value) bodies.push_back(target);
            else if (const auto* player = roster_player(target.uuid)) targets.push_back(player);
        }
        std::optional<EntityTarget> toward;
        if (chosen->empty() || (turn && chosen->size() != 1)) return deliver(frame, false, 0);
        if (chosen->size() > 4096 - transport_count) return std::unexpected("Too many movements.");
        transport_count += chosen->size();
        // Someone to go to or to face.
        struct Subject {
            EntityTarget who;
            Vec3 position;
            Angles angles;
            std::optional<Vec3> eyes;
        };
        const auto subject = [&](std::string_view token) -> std::expected<std::optional<Subject>, std::string> {
            const auto found = everyone(frame, token);
            if (!found) return std::unexpected(found.error());
            if (found->size() != 1) return std::nullopt;
            const auto& who = found->front();
            if (!who.id.value) {
                const auto* player = roster_player(who.uuid);
                if (!player || !player->positioned) return std::nullopt;
                return Subject{who, player->position, {player->yaw, player->pitch}, eyes(player->position, player)};
            }
            const auto body = source.engine.entity(who.dimension, who.id);
            if (!body || body->uuid != who.uuid) return std::nullopt;
            Subject result{who, body->position, {}, {}};
            if (const auto angles = command_rotation(*body)) result.angles = {angles->yaw, angles->pitch};
            if (const auto height = gameplay::entity_eye_height(*body)) {
                result.eyes = body->position;
                result.eyes->y += *height;
            }
            return result;
        };
        const auto gone = [&] {
            if (source.spoken) return refuse({"argument.entity.notfound.entity"}, frame, top, fork);
            return deliver(frame, false, 0);
        };
        const auto [base_yaw, base_pitch] = frame.rotation.value_or(Angles{});
        const auto position = [&](std::size_t first) -> std::optional<Vec3> {
            const bool local = args[first].starts_with('^');
            const auto from = local ? anchor_point(frame) : std::optional{origin(frame)};
            if (!from || (local && !frame.rotation)) return {};
            return view::command_point(args.subspan(first, 3), *from, base_yaw, base_pitch);
        };
        const auto wrap = [](float angle) {
            angle = std::fmod(angle, 360.f);
            if (angle >= 180.f) angle -= 360.f;
            if (angle < -180.f) angle += 360.f;
            return angle;
        };
        const auto first = implicit ? 1u : 2u;
        const auto rotation = turn ? 2u : 5u;
        const bool looking = args.size() > rotation && args[rotation] == "facing";
        PlayerTransport base;
        auto level = frame.level;
        if (destination) {
            const auto place = subject(args.back());
            if (!place) return std::unexpected(place.error());
            if (!*place) return gone();
            toward = (*place)->who;
            level = toward->dimension;
            base.position = (*place)->position;
            base.yaw = wrap((*place)->angles.first);
            base.pitch = wrap((*place)->angles.second);
        } else {
            if (turn) base.mode = looking ? Mode::face : Mode::rotate;
            else {
                auto point = position(first);
                if (point && (!within_border(*point) || std::abs(point->y) > 20000000) && source.spoken)
                    return refuse({"commands.teleport.invalidPosition"}, frame, top, fork);
                if (!point || !within_border(*point) || std::abs(point->y) > 4096) return deliver(frame, false, 0);
                base.position = *point;
                for (unsigned i = 0; i < 3; ++i)
                    if (args[first + i].starts_with('~') || args[first].starts_with('^'))
                        base.relative |= static_cast<std::uint8_t>(1u << i);
                if (looking || args.size() <= rotation) base.relative |= 24;
            }
            if (looking) {
                auto& look = base.look.emplace();
                if (args[rotation + 1] == "entity") {
                    const auto seen = subject(args[rotation + 2]);
                    if (!seen) return std::unexpected(seen.error());
                    if (!*seen) return gone();
                    // Only a player can be tracked by the client's camera.
                    const bool tracked = !(*seen)->who.id.value;
                    const bool high = args.size() == rotation + 4 && args.back() == "eyes";
                    if (high && !(*seen)->eyes) return std::unexpected("Unknown entity eye height.");
                    if (tracked) look.tracked = {(*seen)->who.uuid.high, (*seen)->who.uuid.low};
                    look.eyes = tracked && high;
                    look.point = high ? *(*seen)->eyes : (*seen)->position;
                } else {
                    auto point = position(rotation + 1);
                    if (!point) return deliver(frame, false, 0);
                    look.point = *point;
                }
            } else if (args.size() > rotation) {
                if (!view::rotation_axis(args[rotation], base_yaw, base.yaw) ||
                    !view::rotation_axis(args[rotation + 1], base_pitch, base.pitch)) return deliver(frame, false, 0);
                const bool yaw = args[rotation].starts_with('~'), pitch = args[rotation + 1].starts_with('~');
                if ((yaw || pitch) && !frame.rotation) return deliver(frame, false, 0);
                if (!turn) base.relative |= (yaw ? 8 : 0) | (pitch ? 16 : 0);
            }
        }
        if (!bodies.empty()) {
            if (!source.allow_operations) return std::unexpected("An authorized world operation source is required.");
            if (!turn) {
                // Only the column has to be loaded, also beyond the build limits.
                auto column = block_of(base.position);
                column.y = source.bundle.shape(level).min_y;
                if (!source.engine.block(level, column)) return refuse({"argument.pos.unloaded"}, frame, top, fork);
            }
            // One operation for each level that they leave.
            for (const auto from_level : {DimensionId::overworld, DimensionId::the_nether, DimensionId::the_end}) {
                MoveActors op;
                if (!turn) {
                    op.to = base.position;
                    if (from_level != level) op.level = level;
                }
                for (const auto& body : bodies) {
                    if (body.dimension != from_level) continue;
                    op.targets.push_back({body.id, body.uuid.high, body.uuid.low, body.dimension});
                    if (looking) {
                        // An earlier line of the function may have removed its own source.
                        const auto live = turn ? source.engine.entity(body.dimension, body.id) : std::nullopt;
                        if (turn && !live) return gone();
                        const auto [yaw, pitch] = geometry::body_facing(turn ? live->position : *op.to, base.look->point);
                        op.looks.push_back({yaw, pitch});
                    } else if (turn || destination || args.size() > rotation)
                        op.looks.push_back({turn ? std::fmod(base.yaw, 360.f) : wrap(base.yaw), std::clamp(base.pitch, -90.f, 90.f)});
                }
                if (op.targets.empty()) continue;
                StoredPlacement job;
                job.from = job.to = block_of(origin(frame));
                job.operation = std::move(op);
                if (!valid_operation(*job.operation) || operation_work(*job.operation) > max_writes - report.writes)
                    return std::unexpected("The movement exceeds the server's limits.");
                // The reply below speaks for players and entities together.
                Frame silent = frame;
                silent.stores = 0;
                silent.forwarding = false;
                if (auto ok = defer_operation(std::move(job), silent, false, false); !ok) return ok;
                entities_stale = true;
            }
        }
        std::int32_t count = static_cast<std::int32_t>(bodies.size());
        for (const auto* player : targets) {
            if (!player->positioned || removed_players.contains(player->key)) continue;
            auto* current = projected_player(player->key);
            auto op = base;
            op.player = current->key;
            if (op.mode == Mode::face) {
                std::tie(op.yaw, op.pitch) = geometry::facing_angles(current->position, op.look->point);
            } else if (op.mode == Mode::teleport && !destination && !looking && args.size() > rotation) {
                op.yaw = wrap(op.yaw - ((op.relative & 8) ? current->yaw : 0.f));
                op.pitch = wrap(op.pitch - ((op.relative & 16) ? current->pitch : 0.f));
            }
            if (!op.valid()) return deliver(frame, false, 0);
            const auto target = turn ? current->dimension : level;
            auto inventory = inventory_for(*current);
            if (!inventory) return std::unexpected(inventory.error());
            report.travels |= target != current->dimension; // queueing moves the projected player
            if (!queue_body(target, op)) return std::unexpected("Too many movement admissions.");
            ++slot_writes;
            ++count;
            if (op.mode == Mode::rotate) continue;
            auto& body = *(*inventory)->avatar;
            if (op.mode == Mode::teleport) {
                body.position = current->position = op.position;
                body.dimension = current->dimension = target;
            }
            body.yaw = current->yaw = std::fmod(op.yaw + ((op.relative & 8) ? current->yaw : 0.f), 360.f);
            body.pitch = current->pitch = std::clamp(op.pitch + ((op.relative & 16) ? current->pitch : 0.f), -90.f, 90.f);
        }
        if (count && source.spoken && (top || fork))
            report.statements.push_back(turn ? action_reply::turned(chosen->front()) :
                                        toward ? action_reply::moved(*chosen, *toward) : action_reply::moved(*chosen, base.position));
        return deliver(frame, count != 0, count);
    }

    static EntityTarget identity(const CommandPlayer& player) {
        return {player.dimension, {}, {player.key.hi, player.key.lo}};
    }
    static std::vector<EntityTarget> identities(const auto& players) {
        std::vector<EntityTarget> result;
        for (const auto* player : players) result.push_back(identity(*player));
        return result;
    }

    bool spawn_ticket_fits(std::optional<ChunkPos> center, std::int32_t radius) const {
        if (radius == 0) return true;
        if (!center) return !source.spawn_radius_fits || source.spawn_radius_fits(radius);
        const auto level = static_cast<std::uint8_t>(32 - radius);
        return gameplay::TicketSet{}.add({1, *center, 0, TicketType::start, level},
                                         DimensionId::overworld, 0, source.bundle.limits).has_value();
    }

    std::expected<void, std::string> world_spawn_action(const SpawnPointLine& line, const Frame& frame, bool top, bool fork) {
        if (!authorized_actor() || !source.allow_spawnpoint || !source.settings || frame.uncertain)
            return std::unexpected("A settled world spawn source is required.");
        const auto args = command_words(line.text);
        const bool local = args.size() >= 4 && args[1].starts_with('^');
        const auto start = local ? anchor_point(frame) : std::optional{origin(frame)};
        if (!start || (!frame.rotation && (local || (args.size() == 5 && args[4].starts_with('~')))))
            return std::unexpected("World spawn orientation is unavailable.");
        const auto [yaw, pitch] = frame.rotation.value_or(Angles{});
        const auto home = view::shared_spawn(line.text, args, *start, yaw, pitch);
        if (top) report.reply = Reply::group;
        if (!home) return deliver(frame, false, 0);
        // Both profiles report a successful zero in other dimensions.
        if (frame.level != DimensionId::overworld) return deliver(frame, true, 0);
        const auto edited = rule_edits.find("spawnChunkRadius");
        const auto radius = edited != rule_edits.end() ? edited->second :
            gameplay::game_rule_value(source.bundle, source.rules, "spawnChunkRadius");
        if (!spawn_ticket_fits(chunk_of(home->position), radius)) return deliver(frame, false, 0);
        if (!queue_body(DimensionId::overworld, *home)) return std::unexpected("Too many world spawn updates.");
        report.world_spawn = *home;
        report.show_world_spawn = top;
        if (source.spoken && (top || fork)) report.statements.push_back(action_reply::world_home(home->position, home->angle));
        return deliver(frame, true, 1);
    }

    std::expected<void, std::string> spawnpoint_action(const SpawnPointLine& line, const Frame& frame, bool top, bool fork) {
        if (line.text.starts_with("setworldspawn")) return world_spawn_action(line, frame, top, fork);
        if (!authorized_actor() || !source.allow_spawnpoint || frame.uncertain ||
            source.sender.online.size() > max_source_modifiers - inventory_work)
            return std::unexpected("A settled spawnpoint source is required.");
        inventory_work += source.sender.online.size();
        if (top) report.reply = Reply::group;
        const auto args = command_words(line.text);
        const bool local = args.size() >= 5 && args[2].starts_with('^');
        const auto start = local ? anchor_point(frame) : std::optional{origin(frame)};
        if (!start || (!frame.rotation && (local || (args.size() == 6 && args[5].starts_with('~')))))
            return std::unexpected("Spawnpoint orientation is unavailable.");
        const auto [yaw, pitch] = frame.rotation.value_or(Angles{});
        auto op = view::personal_spawn(line.text, args, *start, yaw, pitch);
        if (!op) return std::unexpected("Invalid spawn point.");
        auto targets = player_group(frame, args.size() > 1 ? args[1] : "@s");
        if (!targets) return std::unexpected(targets.error());
        for (const auto* player : *targets) {
            auto opened = inventory_for(*player);
            if (!opened) return std::unexpected(opened.error());
            op->player = player->key;
            if (!queue_body(frame.level, *op)) return std::unexpected("Too many spawn points.");
            ++slot_writes;
            (*opened)->avatar->respawn = gameplay::RespawnPoint{frame.level, op->position, op->angle, true};
        }
        if (!targets->empty() && source.spoken && (top || fork))
            report.statements.push_back(action_reply::home(identities(*targets), op->position, op->angle,
                                                           std::string(dimension_name(frame.level))));
        return deliver(frame, !targets->empty(), static_cast<int>(targets->size()));
    }

    std::map<std::string, std::int32_t> rule_edits{};
    std::optional<std::uint8_t> new_difficulty{};
    std::optional<WorldBorder> border{};

    std::expected<void, std::string> setting_action(Setting setting, const Frame& frame, bool top) {
        if (!authorized_actor() || !source.settings || report.settings.size() >= max_steps)
            return std::unexpected("An authorized settings source is required.");
        std::int32_t value{};
        setting.success = true;
        setting.visible = top;
        if (auto* rule = std::get_if<SetGameRule>(&setting.value)) {
            if (setting.query) {
                const auto found = rule_edits.find(rule->name);
                rule->value = found == rule_edits.end() ? gameplay::game_rule_value(source.bundle, source.rules, rule->name)
                                                         : found->second;
            } else {
                if (rule->name == "spawnChunkRadius") {
                    const auto center = report.world_spawn ? chunk_of(report.world_spawn->position) : source.world_spawn_column;
                    if (!spawn_ticket_fits(center, rule->value)) return std::unexpected("Spawn ticket outside the world.");
                }
                if (rule->name == "commandModificationBlockLimit") fill_limit = rule->value;
                rule_edits.insert_or_assign(rule->name, rule->value);
            }
            value = rule->value;
        } else if (auto* mode = std::get_if<SetDifficulty>(&setting.value)) {
            const auto before = new_difficulty ? new_difficulty : source.difficulty;
            if (!before) return std::unexpected("Difficulty is unavailable.");
            if (setting.query) value = mode->difficulty = *before;
            else if (mode->difficulty == *before) setting.success = false;
            else new_difficulty = mode->difficulty;
        } else if (!source.allow_default_mode) return std::unexpected("The default game mode is unavailable.");
        if (!setting.query && setting.success) {
            auto body = std::visit([](const auto& op) { return std::make_shared<const CommandBody>(op); }, setting.value);
            setting.admission = queue.next_admission() + report.admissions;
            changes.emplace_back(Spawn{DimensionId::overworld, std::move(body)});
            ++report.admissions;
            const auto* change = std::get_if<SetDefaultGameMode>(&setting.value);
            if (change && source.force_game_mode) {
                if (source.sender.online.size() > max_source_modifiers - inventory_work)
                    return std::unexpected("Too many forced mode changes.");
                inventory_work += source.sender.online.size();
                for (const auto& player : source.sender.online) {
                    auto* after = projected_player(player.key);
                    if (after->game_mode == change->mode) continue;
                    const PlayerMode op{player.key, change->mode, false, true};
                    if (!queue_body(player.dimension, op)) return std::unexpected("Too many forced mode changes.");
                    ++slot_writes;
                    report.modes.push_back(op);
                    after->game_mode = op.mode;
                    if (auto it = player_inventories.find(player.key); it != player_inventories.end())
                        it->second.avatar->game_mode = op.mode;
                    ++value;
                }
            }
        }
        if (top) report.reply = Reply::group;
        const auto ok = setting.success;
        report.settings.push_back(std::move(setting));
        return deliver(frame, ok, value);
    }

    std::expected<void, std::string> border_action(const BorderLine& line, const Frame& frame, bool top, bool fork) {
        if (!authorized_actor() || !source.border || !source.message_wire || frame.uncertain)
            return std::unexpected("The world border is unavailable.");
        auto& now = border ? *border : border.emplace(*source.border);
        auto answer = view::border_answer(line.text, origin(frame), now, source.bundle.protocol >= 770, &source.message_wire());
        if (!answer) return refuse_text(std::move(answer.error().reason), frame, top);
        if (answer->next) {
            if (report.borders.size() >= max_steps || !queue.can_admit(report.admissions + 1))
                return std::unexpected("Too many world border changes.");
            now = *answer->next;
            report.borders.push_back({queue.next_admission() + report.admissions, now, std::move(answer->packet)});
            changes.emplace_back(Spawn{DimensionId::overworld, std::make_shared<const CommandBody>(WorldBorderChange{0, now})});
            ++report.admissions;
        }
        if (top || fork) {
            if (!feedback_budget.spend(answer->reply)) return std::unexpected("World border output too large.");
            report.feedback.push_back(std::move(answer->reply));
        }
        if (top) report.reply = Reply::group;
        return deliver(frame, true, answer->result);
    }

    // A failure whose reason is at hand as text.
    std::expected<void, std::string> refuse_text(Tag reason, const Frame& frame, bool top) {
        // Behind a modifier that can fork the failure stays silent.
        if (top && report.quiet) report.reply = Reply::failed;
        else if (top) {
            if (!feedback_budget.spend(reason)) return std::unexpected("World border output too large.");
            report.feedback.push_back(view::command_feedback::red_line(std::move(reason)));
            report.reply = Reply::group;
        }
        return deliver(frame, false, 0);
    }

    // A known failure answers a direct command with its own text. A branch
    // only loses its result.
    std::expected<void, std::string> refuse(const CommandFailure& failure, const Frame& frame, bool top, bool fork) {
        if (auto ok = deliver(frame, false, 0); !ok) return ok;
        if (top) {
            report.reply = Reply::failed;
            if (source.item_error) source.item_error->failure = failure;
        } else if (fork) report.silent_return = true;
        return {};
    }

    // A replayed fill carries a state mask. Narrow it on the world thread,
    // immediately before the fill runs. If two cells of the very same state
    // disagree, no such mask exists. Never let that broaden a replacement.
    std::expected<void, std::string> filter_contents(FillBlocks& op, const Tag& pattern, const Frame& frame) {
        if (!source.live) {
            if (source.item_error) source.item_error->live = true;
            return std::unexpected("A fill with block data needs the running world.");
        }
        if (frame.invocation != root_invocation || !report.placements.empty() || !source.read_block)
            return std::unexpected("Block data needs a single live fill.");
        const auto a = op.first, b = op.last;
        if (!within_border(a) || !within_border(b) || !source.bundle.shape(frame.level).contains_y(a.y) ||
            !source.bundle.shape(frame.level).contains_y(b.y))
            return std::unexpected("The fill crosses the world limits.");
        const auto volume = (std::int64_t{1} + std::abs(a.x - b.x)) * (1 + std::abs(a.y - b.y)) * (1 + std::abs(a.z - b.z));
        if (std::cmp_greater(volume, max_source_modifiers - area_work))
            return std::unexpected("Block comparison work limit exceeded.");
        area_work += static_cast<std::size_t>(volume);
        std::map<std::uint32_t, bool> accepted;
        for (int y = std::min(a.y, b.y); y <= std::max(a.y, b.y); ++y)
            for (int z = std::min(a.z, b.z); z <= std::max(a.z, b.z); ++z)
                for (int x = std::min(a.x, b.x); x <= std::max(a.x, b.x); ++x) {
                    const BlockPos pos{x, y, z};
                    const auto state = source.engine.block(frame.level, pos);
                    if (!state || state->is_unloaded()) return std::unexpected("The fill needs loaded blocks.");
                    const auto id = gameplay::registry_equivalent(*state);
                    if (!id || !op.filter.contains(*id)) continue;
                    const auto box = source.engine.block_entity(frame.level, pos);
                    if (!box) return std::unexpected("Block contents are unavailable.");
                    const auto root = *box ? source.read_block(**box, *state, pos, {}) :
                        implicit_block_data(*state, pos, source.bundle.protocol == 772);
                    if (!root && (*box || !gameplay::registry::block_entity_type(*id).empty()))
                        return std::unexpected("Block contents are unavailable.");
                    const bool hit = root && nbt_path::matches(*root, pattern);
                    const auto [it, fresh] = accepted.try_emplace(*id, hit);
                    if (!fresh && it->second != hit)
                        return std::unexpected("Cannot filter different contents of the same state.");
                }
        std::vector<std::uint32_t> states;
        for (const auto& [id, hit] : accepted) if (hit) states.push_back(id);
        op.filter = *StateFilter::of(states);
        return {};
    }

    std::expected<void, std::string> operation_action(const OperationLine& line, const Frame& frame, bool top, bool fork) {
        if (!authorized_actor() || !source.allow_operations) return std::unexpected("An authorized world operation source is required.");
        std::vector<std::vector<EntityTarget>> groups;
        for (std::size_t i = 0; i < line.targets.size(); ++i) {
            const auto& token = line.targets[i];
            auto& group = groups.emplace_back();
            if (actor_target(frame, token)) {
                auto found = actor_group(frame, token);
                if (!found) return std::unexpected(found.error());
                group = std::move(*found);
            } else {
                if (source.sender.online.size() > max_source_modifiers - inventory_work)
                    return std::unexpected("Too many player visits.");
                inventory_work += source.sender.online.size();
                auto players = player_group(frame, token);
                if (!players) return std::unexpected(players.error());
                for (const auto* player : *players) group.push_back({player->dimension, {}, {player->key.hi, player->key.lo}});
            }
            if (group.empty()) return refuse({"argument.entity.notfound.entity"}, frame, top, fork);
        }
        if (line.refusal) return refuse(*line.refusal, frame, top, fork);
        if (line.read == OperationLine::Read::list_tags) return list_tags(std::move(groups.front()), frame, top || fork);
        if (line.live()) return live_action(line, frame, top, fork);
        const auto bound = [](const EntityTarget& t) { return BoundActor{t.id, t.uuid.high, t.uuid.low, t.dimension}; };
        const auto all = [&](const std::vector<EntityTarget>& group) {
            std::vector<BoundActor> result;
            result.reserve(group.size());
            for (const auto& target : group) result.push_back(bound(target));
            return result;
        };
        StoredPlacement job;
        job.from = job.to = block_of(origin(frame));
        auto op = *line.operation;
        std::optional<CommandFailure> failure;
        if (auto* tags = std::get_if<EditTags>(&op)) tags->targets = all(groups.front());
        else if (const auto* run = std::get_if<ScheduleFunction>(&op)) {
            const auto id = ids.find(run->id);
            if (!run->tag && (id == ids.end() || programs[id->second].forbidden)) failure = CommandFailure{"arguments.function.unknown", {run->id}};
            else if (!run->tag && programs[id->second].macro) failure = CommandFailure{"commands.schedule.macro"};
            else if (!run->delay) failure = CommandFailure{"commands.schedule.same_tick"};
        } else if (auto* ride = std::get_if<RideAction>(&op)) {
            ride->rider = bound(groups[0].front());
            if (groups.size() > 1) ride->vehicle = bound(groups[1].front());
        } else if (auto* enchant = std::get_if<EnchantAction>(&op)) {
            enchant->targets = all(groups.front());
            const auto* data = source.inventory_data;
            if (!data) return std::unexpected("Enchantment data is unavailable.");
            if (const auto limit = gameplay::enchantment_limit(*data, enchant->enchantment); limit && enchant->level > *limit)
                failure = CommandFailure{"commands.enchant.failed.level", {enchant->level, *limit}};
        } else if (auto* attribute = std::get_if<SetAttribute>(&op)) {
            attribute->target = bound(groups[0].front());
        } else if (auto* damage = std::get_if<DamageAction>(&op)) {
            damage->target = bound(groups[0].front());
            if (groups.size() > 1) damage->direct = bound(groups[1].front());
            if (groups.size() > 2) damage->cause = bound(groups[2].front());
            if (!line.positions.empty()) {
                damage->at = exact_point(line.positions.front(), frame);
                if (!damage->at) return std::unexpected("The damage position needs a settled source.");
            }
        } else if (auto* spread = std::get_if<SpreadPlayers>(&op)) {
            spread->targets = all(groups.front());
            const auto start = frame.uncertain ? std::nullopt : std::optional{origin(frame)};
            const std::array<std::string_view, 3> axes{line.center[0], "~", line.center[1]};
            const auto center = start ? view::command_point(axes, *start, 0, 0) : std::nullopt;
            if (!center) return std::unexpected("The spread center needs a settled source.");
            spread->x = static_cast<float>(center->x);
            spread->z = static_cast<float>(center->z);
        } else if (auto* clone = std::get_if<CloneAction>(&op)) {
            const auto level = [&](const std::string& name) -> std::optional<DimensionId> {
                if (name.empty()) return frame.level;
                const auto found = dimension_by_name(name);
                if (!found) failure = CommandFailure{"argument.dimension.invalid", {name}};
                return found;
            };
            const auto from = level(line.dimensions[0]), to = from ? level(line.dimensions[1]) : std::nullopt;
            if (from && to) {
                clone->source = *from;
                clone->target = *to;
                if (!operation_corner(line.positions[0], frame, clone->first) || !operation_corner(line.positions[1], frame, clone->last) ||
                    !operation_corner(line.positions[2], frame, clone->to))
                    return std::unexpected("The clone region needs a settled source.");
            }
        } else if (auto* fill = std::get_if<FillBlocks>(&op)) {
            if (!operation_corner(line.positions.front(), frame, fill->first) || !operation_corner(line.positions.back(), frame, fill->last))
                return std::unexpected("The placement needs a settled source.");
            if (line.filter_data) {
                if (fork) return std::unexpected("A fill with block data cannot fork.");
                if (auto ok = filter_contents(*fill, *line.filter_data, frame); !ok) return ok;
            }
        } else if (auto* biome = std::get_if<FillBiome>(&op)) {
            if (!operation_corner(line.positions[0], frame, biome->first) || !operation_corner(line.positions[1], frame, biome->last))
                return std::unexpected("The biome region needs a settled source.");
        }
        if (failure) return refuse(*failure, frame, top, fork);
        if (!valid_operation(op) || operation_work(op) > max_writes - report.writes)
            return std::unexpected("The operation exceeds the server's limits.");
        job.operation = std::move(op);
        const auto index = report.placements.size();
        auto ok = defer_operation(std::move(job), frame, top, fork);
        if (ok) {
            report.placements[index].typed = line.typed;
            report.placements[index].speaker = frame.entity;
            if (const auto* actor = frame.actor ? frame.actor : caller(); actor && !frame.entity)
                report.placements[index].speaker = EntityTarget{actor->dimension, {}, {actor->key.hi, actor->key.lo}};
        }
        return ok;
    }

    // Reads of the terrain and the level's random state must see everything
    // before them, so a private plan declines and the world runs the line.
    std::expected<void, std::string> live_action(const OperationLine& line, const Frame& frame, bool top, bool fork) {
        if (!source.live) {
            if (source.item_error) source.item_error->live = true;
            return std::unexpected("This command needs the running world.");
        }
        // The lines before it are not in the world yet.
        if (frame.invocation != root_invocation && !frame.invocation->placements_only)
            return std::unexpected("Generation needs the live level.");
        auto at = block_of(origin(frame));
        if (!line.positions.empty() && !operation_corner(line.positions.front(), frame, at))
            return std::unexpected("The placement needs a settled source.");
        auto answer = source.live(line, frame.level, at);
        if (top) {
            if (!feedback_budget.spend(answer.reply)) return std::unexpected("Placement reply too large.");
            report.feedback.push_back(std::move(answer.reply));
            report.reply = Reply::group;
        } else if (fork) report.silent_return = true;
        return deliver(frame, answer.success, answer.success);
    }

    // World bounds are the operation's own business: it reports them.
    bool operation_corner(const std::array<std::string, 3>& axes, const Frame& frame, BlockPos& at) const {
        const std::array<std::string_view, 3> view{axes[0], axes[1], axes[2]};
        Position position;
        at = block_of(origin(frame));
        return position.parse(view, source.bundle, true, true) && !(position.relative_axes() & frame.uncertain) &&
               stored_position(position, frame, at);
    }

    std::optional<Vec3> exact_point(const std::array<std::string, 3>& axes, const Frame& frame) const {
        const std::array<std::string_view, 3> view{axes[0], axes[1], axes[2]};
        const bool local = view[0].starts_with('^');
        const auto start = local ? anchor_point(frame) : frame.uncertain ? std::nullopt : std::optional{origin(frame)};
        if (!start || (local && !frame.rotation)) return {};
        const auto [yaw, pitch] = frame.rotation.value_or(Angles{});
        return view::command_point(view, *start, yaw, pitch);
    }

    std::expected<void, std::string> list_tags(std::vector<EntityTarget> targets, const Frame& frame, bool visible) {
        std::set<std::string> names;
        for (const auto& target : targets) {
            const auto add = [&](const gameplay::EntityTags& tags) { names.insert(tags.values().begin(), tags.values().end()); };
            if (target.id.value) {
                const auto body = source.engine.entity(target.dimension, target.id);
                if (body) add(body->tags());
            } else if (const auto user = source.engine.player({target.uuid.high, target.uuid.low}); user && user->avatar)
                add(user->avatar->labels);
        }
        const auto count = static_cast<std::int32_t>(names.size());
        if (visible) {
            if (!source.answer_tags) return std::unexpected("Tag reply unavailable.");
            if (!source.answer_tags({std::move(targets), {names.begin(), names.end()}}))
                return std::unexpected("Tag reply exceeds its limit.");
            report.silent_return = true;
        }
        return deliver(frame, true, count);
    }

    std::optional<gameplay::BossBars> bars{};
    std::size_t bar_writes{}, bar_members{};
    text::Budget feedback_budget{};

    std::expected<void, std::string> force_action(const ForceLine& line, const Frame& frame, bool top, bool fork) {
        if (!authorized_actor() || !source.forced || !source.allow_operations || frame.uncertain)
            return std::unexpected("Forced chunks unavailable.");
        if (!report.forced) {
            report.forced = std::make_shared<runtime::ForcedChunks>(source.forced());
            for (const auto& entries : report.forced->columns) {
                if (entries.size() > target_budget) return std::unexpected("Too many forced chunks.");
                target_budget -= entries.size();
            }
        }
        const auto count = report.forced->columns.at(std::to_underlying(frame.level)).size();
        if (count > target_budget) return std::unexpected("Too many forced chunk visits.");
        target_budget -= count;
        CommandQueue writes;
        protocol::nbt::Tag output;
        std::int32_t result{};
        const bool ok = view::plan_forceload(*report.forced, writes, source.bundle, frame.level, origin(frame), line.text, output, result);
        for (auto& command : writes.drain())
            if (!queue_body(frame.level, std::move(command.body))) return std::unexpected("Too many forced chunk changes.");
        if (top) report.reply = Reply::group;
        if (top || (fork && ok)) {
            if (!feedback_budget.spend(output)) return std::unexpected("Forced chunk reply too large.");
            report.feedback.push_back(std::move(output));
        }
        return deliver(frame, ok, result);
    }

    std::expected<void, std::string> attribute_action(const AttributeLine& line, const Frame& frame, bool top, bool fork) {
        if (!authorized_actor() || !source.allow_attributes || !source.open_inventory ||
            source.sender.online.size() > max_source_modifiers - inventory_work)
            return std::unexpected("Attribute query unavailable.");
        inventory_work += source.sender.online.size();
        const auto query = view::parse_attribute(line.text, command_words(line.text), source.bundle.protocol, true);
        if (!query) return std::unexpected("Invalid attribute query.");
        const CommandPlayer* user{};
        std::optional<gameplay::Entity> body;
        if (actor_target(frame, query->target)) {
            auto found = actors(frame, query->target, false);
            if (!found) return std::unexpected(found.error());
            user = found->user;
            if (!found->mobs.empty()) {
                body = source.engine.entity(found->mobs.front().dimension, found->mobs.front().id);
                if (!body || body->uuid != found->mobs.front().uuid) return std::unexpected("The entity is no longer available.");
            }
        } else {
            const auto player = target(frame, query->target, true);
            if (!player) return std::unexpected(std::string(player.error()));
            user = *player;
        }
        if (!user && !body) return refuse({"argument.entity.notfound.entity"}, frame, top, fork);
        const bool written = std::ranges::any_of(report.placements, [](const auto& job) {
            return job.command.operation && std::holds_alternative<SetAttribute>(*job.command.operation);
        });
        std::optional<gameplay::AttributeReading> reading;
        std::expected<Tag, view::command_feedback::CommandError> reply;
        if (body) {
            if (written || entities_stale) return std::unexpected("Wait for earlier changes of entities.");
            const auto* tables = protocol::ContentTables::for_protocol(source.bundle.protocol);
            const auto name = tables ? view::data_entity_name(*body, *tables) : std::nullopt;
            if (!name) return std::unexpected("Unknown entity name.");
            reading = gameplay::read_attribute(*body, query->attribute, source.bundle.protocol, source.inventory_data);
            if (body->living_body()) reply = view::attribute_reply(*query, *name, reading);
            else reply = std::unexpected(view::attribute_body_error(*name));
        } else {
            gameplay::PlayerInventory inventory;
            if (written || !report.effects.empty() || !report.modes.empty() || player_inventories.contains(user->key) ||
                !source.open_inventory(user->key, inventory) || !inventory.avatar)
                return std::unexpected("Wait for earlier player changes.");
            reading = view::player_reading(*query, gameplay::player::attributes(inventory, source.inventory_data));
            reply = view::attribute_reply(*query, Tag::string(std::string(user->name)), reading);
        }
        const auto number = reply ? query->result(*query->read(*reading)) : 0;
        if (top) report.reply = Reply::group;
        if (top || (fork && reply)) {
            auto output = reply ? std::move(*reply) :
                view::command_feedback::diagnostic(line.text, reply.error(), source.bundle.protocol == 772).message;
            if (!feedback_budget.spend(output)) return std::unexpected("Attribute output too large.");
            report.feedback.push_back(std::move(output));
        }
        return deliver(frame, reply.has_value(), number);
    }

    std::expected<void, std::string> bar_action(const BarLine& line, const Frame& frame, bool top, bool fork) {
        if (!authorized_actor() || !source.bars || !source.allow_operations)
            return std::unexpected("Boss bars unavailable.");
        if (!bars) {
            if (!queue.all_pending([](auto, const CommandBody& body, auto) {
                    return !contracts::holds_alternative<BossMutation>(body);
                })) return std::unexpected("Wait for earlier boss bar changes.");
            bars.emplace(*source.bars);
        }
        const bool modern = source.bundle.protocol == 772;
        const bool visible = top || fork;
        if (top) report.reply = Reply::group;
        using protocol::nbt::Tag;
        std::vector<Tag> names;
        const auto label = [&](const CommandPlayer& player) {
            names.push_back(view::player_label(source.scores, {player.key.hi, player.key.lo}, std::string(player.name), modern));
        };
        const auto answer = [&](Tag reply) {
            if (!feedback_budget.spend(reply)) return false;
            report.feedback.push_back(std::move(reply));
            return true;
        };
        if (const auto* read = std::get_if<view::BossRead>(&line.command)) {
            const auto* bar = bars->find(read->id);
            using Field = view::BossRead::Field;
            const bool success = bar || read->field == Field::list;
            auto value = static_cast<std::int32_t>(bars->entries().size());
            if (bar) {
                if (read->field == Field::players) {
                    value = 0;
                    if (source.sender.online.size() > max_source_modifiers - inventory_work)
                        return std::unexpected("Too many boss bar queries.");
                    inventory_work += source.sender.online.size();
                    for (const auto& player : source.sender.online)
                        if (std::ranges::binary_search(bar->players, player.key)) {
                            ++value;
                            if (visible) label(player);
                        }
                } else value = read->field == Field::value ? bar->value :
                               read->field == Field::maximum ? bar->maximum : bar->visible;
            }
            if ((top || (fork && success)) && !answer(view::boss_query(*read, *bars, bars->order(), modern, names)))
                return std::unexpected("Boss bar output too large.");
            return deliver(frame, success, success ? value : 0);
        }
        auto change = std::get<BossMutation>(line.command);
        if (!line.dynamic.empty()) {
            CommandFailure failure;
            const auto words = text_source(frame);
            const view::ResolveText shown = [&](const Tag& text) -> std::expected<Tag, view::command_feedback::CommandError> {
                auto resolved = text::resolve(text, words, *protocol::ContentTables::for_protocol(source.bundle.protocol));
                if (resolved) return std::move(*resolved);
                failure.key = resolved.error();
                return std::unexpected(view::command_feedback::CommandError{});
            };
            auto read = view::boss_write(true, source.bundle.protocol, line.dynamic, {}, {}, nullptr, nullptr, &shown);
            if (!failure.key.empty()) return refuse(std::move(failure), frame, top, fork);
            if (!read) return std::unexpected("A boss bar name cannot be read now.");
            change = std::move(*read);
        }
        if (!line.target.empty()) {
            if (source.sender.online.size() > max_source_modifiers - inventory_work)
                return std::unexpected("Too many boss bar selections.");
            inventory_work += source.sender.online.size();
            const auto selected = player_group(frame, line.target);
            if (!selected) return std::unexpected(selected.error());
            if (selected->empty() && !line.target.starts_with('@'))
                return refuse({"argument.entity.notfound.player"}, frame, top, fork);
            if (selected->size() > max_boss_players || selected->size() > 8192 - bar_members)
                return std::unexpected("Too many boss bar recipients.");
            bar_members += selected->size();
            auto& members = std::get<BossMutation::Players>(change.write).members;
            for (const auto* player : *selected) {
                members.push_back(player->key);
                if (visible) label(*player);
            }
            std::ranges::sort(members);
        }
        std::optional<gameplay::BossBar> removed;
        if (visible && std::holds_alternative<BossMutation::Remove>(change.write))
            if (const auto* bar = bars->find(change.id)) removed = *bar;
        const auto result = bars->apply(change);
        if (!result) {
            if (top && !answer(view::boss_failure(result.error(), change, modern)))
                return std::unexpected("Boss bar output too large.");
            return deliver(frame, false, 0);
        }
        if (visible && !answer(view::boss_success(change, removed ? *removed : *bars->find(change.id), modern, names)))
            return std::unexpected("Boss bar output too large.");
        // The new number, the new audience or how many bars there are now. The rest of the changes store zero.
        std::int32_t number{};
        if (const auto* value = std::get_if<BossMutation::Value>(&change.write)) number = value->amount;
        else if (const auto* maximum = std::get_if<BossMutation::Maximum>(&change.write)) number = maximum->amount;
        else if (const auto* players = std::get_if<BossMutation::Players>(&change.write)) number = static_cast<std::int32_t>(players->members.size());
        else if (std::holds_alternative<BossMutation::Create>(change.write) || std::holds_alternative<BossMutation::Remove>(change.write))
            number = static_cast<std::int32_t>(bars->entries().size());
        if (++bar_writes > 4096 || !queue_body(DimensionId::overworld, std::move(change)))
            return std::unexpected("Too many boss bar writes.");
        return deliver(frame, true, number);
    }

    std::expected<void, std::string> effect_action(const EffectLine& line, const Frame& frame, bool top, bool fork) {
        if (!authorized_actor() || !source.allow_effects || !source.message_wire ||
            source.sender.online.size() > max_source_modifiers - inventory_work)
            return std::unexpected("Effect audience unavailable.");
        inventory_work += source.sender.online.size();
        const auto args = command_words(line.text);
        view::CommandEffect effect{};
        const bool local = std::ranges::any_of(args, [](auto arg) { return arg.starts_with('^'); });
        const auto anchor = local ? anchor_point(frame) : std::nullopt;
        if ((args.front() != "stopsound" && frame.uncertain) || (local && (!frame.rotation || !anchor)))
            return std::unexpected("Missing effect origin.");
        const auto [yaw, pitch] = frame.rotation.value_or(Angles{});
        effect.position = origin(frame);
        effect.level = frame.level;
        if (view::parse_effect(effect, line.text, args, source.bundle.protocol, yaw, pitch, anchor,
                               source.components ? *source.components : protocol::ComponentContext{}))
            return std::unexpected("Invalid effect command.");
        const auto players = player_group(frame, effect.target);
        if (!players) return std::unexpected(players.error());
        if (players->empty()) return refuse({"argument.entity.notfound.player"}, frame, top, fork);
        effect.seed = static_cast<std::int64_t>(scatter(source.sound_seed + report.sounds));
        if ((top || fork) && effect.kind == view::CommandEffect::Kind::play && source.scores) {
            const auto board = read_board();
            if (!board) return std::unexpected(board.error());
            effect.scores = *board;
        }
        std::int32_t reached{};
        auto reply = view::stage_effect(effect, source.message_wire(), *players, report.notifications, reached);
        if (!reply) return std::unexpected("Effect delivery exceeds the command budget.");
        if (reply->type() == protocol::nbt::TagType::end)
            return refuse({effect.kind == view::CommandEffect::Kind::play ? "commands.playsound.failed" :
                           "commands.particle.failed"}, frame, top, fork);
        if (effect.kind == view::CommandEffect::Kind::play) ++report.sounds;
        if (top || fork) {
            if (!feedback_budget.spend(*reply)) return std::unexpected("Effect output too large.");
            report.feedback.push_back(std::move(*reply));
        }
        if (top) report.reply = Reply::group;
        return deliver(frame, true, reached);
    }

    std::expected<void, std::string> action(const Step& step, const Frame& frame, bool top, bool fork) {
        if (const auto* failure = std::get_if<CommandFailure>(&step.action))
            return refuse(*failure, frame, top, fork);
        if (const auto* line = std::get_if<std::shared_ptr<const OperationLine>>(&step.action))
            return operation_action(**line, frame, top, fork);
        if (const auto* status = std::get_if<StatusLine>(&step.action))
            return status_action(*status, frame, top, fork);
        if (const auto* xp = std::get_if<ExperienceLine>(&step.action))
            return experience_action(*xp, frame, top, fork);
        if (const auto* transport = std::get_if<TransportLine>(&step.action))
            return transport_action(*transport, frame, top, fork);
        if (const auto* spawn = std::get_if<SpawnPointLine>(&step.action))
            return spawnpoint_action(*spawn, frame, top, fork);
        if (const auto* setting = std::get_if<Setting>(&step.action))
            return setting_action(*setting, frame, top && !fork);
        if (const auto* wall = std::get_if<BorderLine>(&step.action)) return border_action(*wall, frame, top, fork);
        if (const auto* query = std::get_if<AttributeLine>(&step.action))
            return attribute_action(*query, frame, top, fork);
        if (const auto* forced = std::get_if<ForceLine>(&step.action))
            return force_action(*forced, frame, top, fork);
        if (const auto* bar = std::get_if<std::shared_ptr<const BarLine>>(&step.action))
            return bar_action(**bar, frame, top, fork);
        if (const auto* effect = std::get_if<EffectLine>(&step.action))
            return effect_action(*effect, frame, top, fork);
        if (const auto* call = std::get_if<BlockLine>(&step.action)) {
            if (!source.message_wire || !source.sender.allowed)
                return std::unexpected("No authorized message source.");
            auto recipients = selection(frame, *call->text);
            if (frame.entity) recipients.player = {};
            if (call->text->starts_with("teammsg ") || call->text->starts_with("tm ")) {
                if (!source.scores || recipients.online.size() > max_source_modifiers - inventory_work)
                    return std::unexpected("Team audience unavailable.");
                inventory_work += recipients.online.size();
                const auto board = read_board();
                if (!board) return std::unexpected(board.error());
                recipients.scores = *board;
            }
            CommandFailure failure;
            const auto words = text_source(frame);
            const auto count = prepare_message(source, recipients, frame.entity, *call->text, report.notifications, &words, &failure);
            if (!count) return std::unexpected("Message capacity exceeded or invalid text.");
            if (!failure.key.empty()) return refuse(std::move(failure), frame, top, fork);
            if ((top || fork) && source.spoken && *count > 0 && call->text->starts_with("title "))
                if (!title_reply(*call->text, frame, *count)) return std::unexpected("Title reply too large.");
            if (top) report.reply = Reply::group;
            if (source.block_source && root_invocation == frame.invocation)
                report.silent_return = !call->text->starts_with("title ");
            // Behind execute a title answers for each source. The command
            // alone is answered where it was typed.
            if (source.spoken && *count > 0 && (top || fork) && call->text->starts_with("title ") && !step.modifiers.empty()) {
                const auto words = command_words(*call->text);
                const auto verb = words[2];
                const auto key = std::format("commands.title.{}{}.{}", verb == "clear" ? "cleared" : verb == "reset" || verb == "times" ? "" : "show.",
                                             verb == "clear" ? "" : verb, *count == 1 ? "single" : "multiple");
                const auto& sent = report.notifications.messages;
                const auto player = *count != 1 || sent.empty() || sent.back().audience.empty() ? recipients.online.end() :
                    std::ranges::find(recipients.online, sent.back().audience.front(), &CommandPlayer::key);
                auto reply = player == recipients.online.end() ? view::command_feedback::numbered(key, {*count}, source.bundle.protocol == 772) :
                    view::command_feedback::translated(key, [&] {
                        auto fields = Tag::list(protocol::nbt::TagType::compound);
                        fields.push(view::player_label(source.scores, {player->key.hi, player->key.lo}, std::string(player->name), source.bundle.protocol == 772));
                        return fields;
                    }());
                if (!feedback_budget.spend(reply)) return std::unexpected("Title reply too large.");
                report.feedback.push_back(std::move(reply));
            }
            return deliver(frame, *count > 0, *count);
        }
        if (const auto* loot = std::get_if<LootLine>(&step.action))
            return loot_action(*loot, frame, top, fork);
        if (const auto* inventory = std::get_if<InventoryLine>(&step.action))
            return inventory_action(*inventory, frame, top, fork);
        if (const auto* summon = std::get_if<SummonLine>(&step.action)) {
            if (!source.sender.allowed || !source.summon_wire || frame.uncertain ||
                report.writes >= max_writes)
                return std::unexpected("Summoning needs an authorized, settled v15 frame.");
            auto text = summon->text;
            if (const auto words = command_words(text); words.size() > 4 && words[2].starts_with('^')) {
                const auto point = exact_point({std::string(words[2]), std::string(words[3]), std::string(words[4])}, frame);
                if (!point) return std::unexpected("The direction of the execution source is unknown.");
                const auto from = static_cast<std::size_t>(words[2].data() - text.data());
                const auto to = static_cast<std::size_t>(words[4].data() + words[4].size() - text.data());
                text.replace(from, to - from, std::format("{:.17f} {:.17f} {:.17f}", point->x, point->y, point->z));
            }
            if (const auto words = command_words(text); source.spoken && words.size() > 1)
                for (const std::string kind : {"minecraft:player", "minecraft:fishing_bobber"})
                    if (words[1] == kind || words[1] == std::string_view(kind).substr(10))
                        return refuse({"entity.not_summonable", {kind}}, frame, top, fork);
            auto built = prepare_summon(source.bundle, *source.summon_wire, text, frame.level, origin(frame));
            if (built.data && source.allow_operations) {
                StoredPlacement job;
                job.from = job.to = built.block;
                job.operation = std::move(*built.data);
                return defer_operation(std::move(job), frame, top, fork);
            }
            if (!built.body || !supports_extension({0, *built.body, frame.level}, portal_rules, source.bundle.id)) {
                if (frame.capturing()) return deliver(frame, false, 0);
                return std::unexpected("Invalid summon.");
            }
            if (frame.capturing()) {
                StoredPlacement receipt;
                receipt.from = receipt.to = built.block;
                if (!receipt.summon.assign({0, *built.body, frame.level}))
                    return std::unexpected("Unsupported summon result.");
                return defer_operation(std::move(receipt), frame, top, fork);
            }
            auto column = built.block;
            column.y = source.bundle.shape(frame.level).min_y;
            if (!source.engine.block(frame.level, column)) return std::unexpected("Unloaded destination.");
            if (source.spoken && (top || fork)) report.births.push_back(queue.next_admission() + report.admissions);
            changes.emplace_back(Spawn{frame.level, std::move(built.body)});
            ++report.admissions;
            ++report.writes;
            entities_stale = true;
            if (top) report.reply = Reply::placement;
            return {};
        }
        if (const auto* read = std::get_if<SessionRead>(&step.action)) {
            if (!authorized_actor()) return std::unexpected("Unauthorized query.");
            if (read->text.starts_with("debug function ") && frame.forwarding)
                return refuse({"commands.debug.function.noReturnRun"}, frame, top, fork);
            if (read->text == "version") {
                if (top) report.reply = Reply::group;
                if (top || fork) for (auto& line : view::command_feedback::version_reply()) {
                    if (!feedback_budget.spend(line)) return std::unexpected("Query output too large.");
                    report.feedback.push_back(std::move(line));
                }
                return deliver(frame, true, 0);
            }
            if (!source.read_session) return std::unexpected("This query has no session to answer it.");
            const auto before = report.feedback.size();
            if (read->grant_criterion && !frame.invocation->grants_only)
                return std::unexpected("Expected a direct call granting criteria to the sender.");
            const auto value = source.read_session(read->text, !read->grant_criterion && (top || fork) ? &report.feedback : nullptr,
                                                   text_source(frame));
            for (std::size_t i = before; i < report.feedback.size(); ++i)
                if (!feedback_budget.spend(report.feedback[i])) return std::unexpected("Query output too large.");
            if (!value && (read->text == "help" || read->text.starts_with("help ")))
                return refuse({"commands.help.failed"}, frame, top, fork);
            if (!value && source.item_error && source.item_error->failure) {
                if (source.item_error->failure->cursor) return std::unexpected("Invalid session command.");
                return deliver(frame, false, 0);
            }
            if (!value) return std::unexpected("This query is disabled.");
            if (top) report.reply = Reply::group;
            const bool book = read->text.starts_with("recipe ") || read->text.starts_with("advancement ");
            return deliver(frame, !book || *value != 0, *value);
        }
        if (const auto* literal = std::get_if<LiteralReturn>(&step.action)) {
            if (!source.sender.allowed) return std::unexpected("An authorized return is required.");
            if (top) report.silent_return = true;
            if (source.block_source && root_invocation == frame.invocation) block_result = literal->success;
            frame.invocation->answer = FunctionExit{literal->success, literal->value};
            return store_result(frame.stores, literal->success, literal->value);
        } else if (const auto* call = std::get_if<std::size_t>(&step.action)) {
            if (top) report.reply = Reply::function;
            const auto fail = [&]() -> std::expected<void, std::string> {
                if (!frame.forwarding) return deliver(frame, false, 0);
                frame.invocation->answer = FunctionExit{false, 0, 0, true};
                return {};
            };
            if (*call >= programs.size()) return fail();
            const auto& program = programs[*call];
            if (program.forbidden) {
                if (top && source.spoken) return refuse({"arguments.function.unknown", {program.name}}, frame, top, fork);
                return fail();
            }
            if (!program.error.empty() && (source.scripted || frame.invocation != root_invocation)) return fail();
            std::optional<Tag> loaded;
            const Tag* input{};
            if (step.arguments) {
                if (!source.sender.allowed) return std::unexpected("An authorized function source is required.");
                input = std::get_if<Tag>(step.arguments.get());
                if (!input) {
                    auto selected = arguments(program, std::get<DataRead>(*step.arguments), frame, top);
                    if (!selected) return std::unexpected(selected.error());
                    if (!*selected) {
                        if (top && source.spoken && report.function_failure && !frame.forwarding) {
                            auto reason = *std::exchange(report.function_failure, {});
                            return refuse({std::move(reason.key), {reason.arguments.begin(), reason.arguments.end()}}, frame, top, fork);
                        }
                        return fail();
                    }
                    loaded = std::move(*selected);
                    input = &*loaded;
                }
            }
            if (source.split_calls && frame.invocation == root_invocation) {
                if (program.tag && program.steps.empty()) return fail();
                const auto ready = split(program, frame, input, top);
                if (!ready) return std::unexpected(ready.error());
                return *ready ? std::expected<void, std::string>{} : fail();
            }
            const auto result = invoke(program, frame, false, top, input);
            if (!result) return std::unexpected(result.error());
            if (!*result) return {};
            const auto& value = **result;
            if (value.failed_call) return fail();
            if (value.pending) {
                if (frame.forwarding) frame.invocation->answer = value;
                return {};
            }
            return deliver(frame, value.success, value.value);
        } else if (const auto* placement = std::get_if<Placement>(&step.action)) {
            if (frame.uncertain & (placement->from.relative_axes() | placement->to.relative_axes()))
                return std::unexpected("Wait for the player's accepted position.");
            // The deferred receipt carries a command memory or a passive
            // spawner only. Preserve other records on the SetBlock path.
            const bool plain = !placement->editor && !placement->treasure && !placement->device &&
                               !placement->hive && !placement->heart && !placement->plan &&
                               (!placement->spawner || !placement->spawner->extended());
            if (frame.capturing() && !plain)
                return std::unexpected("Stored placement cannot carry this block data.");
            if (frame.capturing() || ((source.spoken || source.block_source) && (top || fork) && plain)) return defer(*placement, frame, top, fork);
            auto a = frame.origin, b = frame.origin;
            if (!resolve(placement->from, frame, a) || !resolve(placement->to, frame, b))
                return std::unexpected("Invalid position or block limit exceeded.");
            const auto box = placement->box(a, b);
            if (!box || box->volume > max_writes - report.writes ||
                (placement->fill && std::cmp_greater(box->volume, fill_limit)))
                return std::unexpected("Invalid position or block limit exceeded.");
            // The world changes a large box at once. Here it would take one place of the queue for each block.
            constexpr std::size_t max_listed = 4096;
            if (placement->fill && source.block_source && plain && box->volume > max_listed)
                return defer(*placement, frame, top, fork);
            if (placement->fill && source.item_error && box->volume > max_listed &&
                source.bundle.rules && source.bundle.rules->id == portal_rules) {
                source.item_error->live = true;
                return std::unexpected("This command needs the running world.");
            }
            if (top) report.reply = Reply::placement;
            changes.emplace_back(Region{frame.level, *box});
            report.writes += box->volume;
            report.admissions += box->volume;
        } else if (const auto* op = std::get_if<TemplatePlacement>(&step.action)) {
            if (top) report.reply = Reply::placement;
            return place(*op, frame);
        } else if (const auto* edit = std::get_if<StorageAction>(&step.action)) {
            return mutate(**edit, frame, top, fork);
        } else if (const auto* read = std::get_if<DataRead>(&step.action)) {
            return data_get(*read, frame, top, fork);
        } else if (const auto* target = std::get_if<Locate>(&step.action)) {
            if (!authorized_actor() || frame.uncertain ||
                (top && (!source.answer_structure ||
                         source.score_reply_slots < (frame.capturing() ? 2u : 1u))))
                return std::unexpected("Structure query needs a settled authorized source.");
            auto result = target->place ? find_place(source, frame.level, frame.origin, target->name)
                                        : structures.run(source, frame.level, frame.origin, target->name);
            if (!result) return std::unexpected(result.error());
            if (!result->answer) {
                if (auto ok = deliver(frame, false, 0); !ok) return ok;
                if (top) {
                    report.reply = Reply::failed;
                    if (source.item_error)
                        *source.item_error = {target->place ? "commands.locate.poi.not_found"
                                              : result->label.empty() ? "commands.locate.structure.invalid"
                                                                   : "commands.locate.structure.not_found",
                                              {}, target->name};
                }
                return {};
            }
            if (auto ok = deliver(frame, true, result->answer->distance); !ok) return ok;
            if (top) {
                if (!source.answer_structure(*result->answer))
                    return std::unexpected("Structure reply unavailable.");
                report.reply = Reply::data;
            }
            return {};
        } else if (const auto* team = std::get_if<TeamLine>(&step.action)) {
            return team_action(*team, frame, top, fork);
        } else if (const auto* score = std::get_if<ScoreLine>(&step.action)) {
            if (!source.scores || !source.sender.allowed) return std::unexpected("Scoreboard access is disabled.");
            if (score->text.starts_with("trigger ") && (frame.entity || (!frame.actor && !caller())))
                return deliver(frame, false, 0);
            const auto entities = resolver(frame);
            auto sender = selection(frame, score->text);
            sender.entities = &entities;
            auto request = parse_score_batch(score->text, sender);
            if (!request && source.spoken)
                for (const auto word : command_words(score->text)) {
                    if (!word.starts_with('@') || !actor_target(frame, word)) continue;
                    const auto found = actor_group(frame, word);
                    if (found && found->empty()) return refuse({"argument.entity.notfound.entity"}, frame, top, fork);
                }
            if (!request) return std::unexpected("Invalid scoreboard statement for this source.");
            if (!source.score_reply_available && (top || std::holds_alternative<ScoreWrites>(*request)))
                return std::unexpected("Too many pending scoreboard requests.");
            const bool capture = frame.capturing();
            if (capture && top && source.score_reply_slots < 2)
                return std::unexpected("Too few reply slots for command and stored result.");
            if (auto* query = std::get_if<ScoreQuery>(&*request)) {
                ScoreResult value{0};
                if (!top || capture || source.block_source) {
                    const auto board = read_board();
                    if (!board) return std::unexpected(board.error());
                    value = score_query_result(**board, *query);
                }
                if (top) {
                    report.reply = Reply::score_read;
                    report.query = std::move(*query);
                } else {
                    report.last_read = value;
                    ++report.reads;
                }
                return deliver(frame, value.has_value(), value.value_or(0));
            }
            auto& group = std::get<ScoreWrites>(*request);
            const auto value = stage_score(group, top, capture || source.block_source);
            if (!value) return std::unexpected(value.error());
            return deliver(frame, value->has_value(), value->value_or(0));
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
            // Time reports the point within the day. Weather returns
            // the supplied tick duration or -1 when the game chooses.
            int answer = result->answer;
            if (calendar->kind == Calendar::set) answer %= 24000;
            if (calendar->kind == Calendar::weather) answer = calendar->ticks ? calendar->ticks : -1;
            return deliver(frame, true, answer);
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
            } else if (const auto* entry = std::get_if<CommandStorage>(&change)) {
                if (!target.admit(*entry)) return false;
            } else if (const auto* edit = std::get_if<BlockEdit>(&change)) {
                if (!target.admit(edit->second, edit->first)) return false;
            } else if (const auto* spawn = std::get_if<Spawn>(&change)) {
                if (!target.admit(*spawn->second, spawn->first)) return false;
            } else if (const auto* open = std::get_if<Opening>(&change)) {
                if (!target.admit(open->second, open->first)) return false;
            } else if (const auto* placement = std::get_if<Deferred>(&change)) {
                if (!target.admit(report.placements[placement->receipt].command, placement->level)) return false;
            } else if (const auto* time = std::get_if<SetDayTime>(&change)) {
                if (!target.admit(*time)) return false;
            } else if (!target.admit(std::get<SetWeather>(change))) return false;
        }
        return true;
    }
};
} // namespace

bool settled_blocks(const CommandSource& source, const CommandQueue& queue) { return readable(source, queue); }

std::optional<BlockPos> container_position(std::span<const std::string_view> position,
                                           const CommandSource& source, const CommandQueue& queue) {
    const auto& bundle = source.bundle;
    if (!bundle.rules || bundle.rules->id != portal_rules || position.size() != 3 ||
        !valid_dimension(static_cast<std::uint8_t>(source.level)) || !readable(source, queue))
        return {};
    Position pos;
    const std::vector<Program> empty;
    const Ids ids;
    const Templates models;
    const Plan reader{source, queue, empty, ids, models, 0, source.day_time, 0};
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
    if (slot < 0 || !std::cmp_less(slot, contents->slots.size()))
        return std::unexpected(Error{destination ? "commands.item.target.no_such_slot" :
                                                    "commands.item.source.no_such_slot"});
    std::optional<ResolveLoot> opens;
    if (contents->loot && !destination) {
        Revealed draws;
        if (!reveal(source, *contents, draws)) return std::unexpected(Error{});
        opens = ResolveLoot{at, contents->loot.seed};
    }
    return ContainerSlot{at, std::move(contents->slots[slot]), opens};
}

struct Functions::Start {
    std::shared_ptr<const Step> root;
    std::string_view called;
    const Suspension* rest{};
    std::span<const std::optional<EntityTarget>> born{};
};

std::expected<CommandReport, std::string> Functions::run(const Start& start, const CommandSource& source, CommandQueue& queue) const {
    const auto& [root, called, rest, born] = start;
    const auto& bundle = source.bundle;
    const Index empty;
    const auto& index = index_ ? *index_ : empty;
    const auto chain = gameplay::game_rule_value(bundle, source.rules, "maxCommandChainLength");
    const auto limit = gameplay::game_rule_value(bundle, source.rules, "commandModificationBlockLimit");
    Plan plan{source, queue, index.programs, index.ids, index.models, limit, source.day_time,
              source.work ? std::min(max_steps, source.work->left() + 1) : max_steps};
    CommandSource::Chain own{static_cast<std::size_t>(std::clamp(chain, 1, 65536))};
    plan.chain = source.chain ? source.chain : &own;
    plan.root = root;
    plan.called = called;
    Invocation invocation;
    std::vector<Frame> frames;
    if (!rest) frames.push_back(plan.initial_frame());
    else {
        plan.stored = rest->stored;
        plan.bound_keys = rest->bound_keys;
        for (std::size_t i = 0; i < rest->sources.size(); ++i)
            if (i < born.size() && born[i]) {
                auto& frame = frames.emplace_back(rest->sources[i]);
                if (auto ok = plan.bind(frame, *born[i], ExecutionPlayer::Mode::as, false); !ok) frames.pop_back();
            }
    }
    for (auto& frame : frames) frame.invocation = &invocation;
    plan.root_invocation = &invocation;
    plan.report.reply = CommandReport::Reply::group;
    plan.report.quiet = source.spoken && can_fork(root->modifiers, std::holds_alternative<std::monostate>(root->action));
    if (frames.empty()) {
        if (rest && source.item_error) {
            source.item_error->key = "commands.summon.failed";
            return std::unexpected("No source was summoned.");
        }
        plan.report.reply = CommandReport::Reply::skipped;
        return std::move(plan.report);
    }
    const auto planned = plan.collect(*root, frames, rest ? rest->next : 0, true);
    if (source.work) // Who started this has paid for the first step.
        source.work->take(std::max(plan.report.steps, std::size_t{1}) - 1 +
                          (max_source_modifiers - plan.target_budget + plan.visits) / runtime::FunctionBudget::visits_per_step);
    if (auto* error = source.item_error; error && plan.report.quiet)
        // An error with a place in the text is one of syntax.
        error->silent |= error->failure ? !error->failure->cursor : !error->key.empty() && !error->cursor;
    if (!planned) {
        if (source.item_error) source.item_error->planning = true;
        return std::unexpected(planned.error());
    }
    auto& report = plan.report;
    if (plan.cut) {
        // A typed command with functions runs again in the world, which
        // does its lines one after the other up to the end of the chain.
        if (!source.split_calls && (std::holds_alternative<std::size_t>(root->action) ||
                                    std::ranges::any_of(root->modifiers, [](const Modifier& m) { return function_test(m) != nullptr; }))) {
            if (source.item_error) source.item_error->planning = true;
            return std::unexpected("The chain of commands ends in a function.");
        }
        report.cut = report.silent_return = true;
        report.calls.clear();
    }
    else if (invocation.answer && invocation.answer->failed_call) report.stopped = true;
    else if (invocation.answer && !invocation.answer->pending) report.answer = {invocation.answer->success, invocation.answer->value};
    // A storage-only destination needs no extra scoreboard marker.
    if (report.direct_score == report.last_score) report.direct_score = 0;
    if (report.reply == CommandReport::Reply::function) {
        if (root->arguments) report.function = index.programs[std::get<std::size_t>(root->action)].name;
        else report.function = called;
    }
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

std::expected<CommandReport, std::string> Functions::resume(
    const Suspension& rest, std::span<const std::optional<EntityTarget>> born, const CommandSource& source,
    CommandQueue& queue) const {
    if (source.item_error) *source.item_error = {};
    return run({rest.step, rest.called, &rest, born}, source, queue);
}

std::expected<CommandReport, std::string> Functions::deliver(
    const Suspension& receipt, bool success, std::int32_t value, const CommandSource& source, CommandQueue& queue) const {
    if (source.item_error) *source.item_error = {};
    const auto& index = *index_;
    Plan plan{source, queue, index.programs, index.ids, index.models, 0, source.day_time, 1};
    plan.root = receipt.step;
    plan.stored = receipt.stored;
    if (auto ok = plan.store_result(receipt.sources.front().stores, success, value); !ok) return std::unexpected(ok.error());
    if (!queue.can_admit(plan.report.admissions) || !plan.admit(queue)) return std::unexpected("Command does not fit the queue.");
    return std::move(plan.report);
}

std::expected<CommandReport, std::string> Functions::execute(
    std::string_view command, const CommandSource& source, CommandQueue& queue) const {
    if (source.item_error) *source.item_error = {};
    if (command.size() > (source.split_calls ? 3 * max_line : source.block_source || source.spoken ? 3 * CommandMemory::max_command : 1024)) return std::unexpected("Command too long.");
    const auto words = command_words(command);
    if (words.empty() || (!source.block_source && words.front() != "function" && words.front() != "execute" && words.front() != "place" &&
                          !(words.front() == "return" && source.sender.allowed) &&
                          !(words.front() == "locate" && source.sender.allowed) &&
                          !(words.front() == "loot" && source.spoken && source.sender.allowed && source.inventory_access.loot) &&
                          !((words.front() == "team" || words.front() == "trigger") && source.sender.allowed && source.scores) &&
                          !(words.front() == "data" && words.size() >= 6 && words[2] == "block" &&
                            words[1] != "get" && source.sender.allowed && source.read_block) &&
                          !(source.sender.allowed && source.read_entity && source.spoken && words.front() == "data" &&
                            words.size() >= 4 && (words[2] == "entity" ||
                                                  (words[1] == "modify" && words[2] == "storage" && source.modify_storage))) &&
                          !(source.sender.allowed && source.read_entity &&
                            (words.front() == "scoreboard" || (source.allow_kill && words.front() == "kill") ||
                             (source.allow_effects && words.front() == "effect"))) &&
                          !(source.sender.allowed && source.allow_operations &&
                            (operation_command(words.front()) || attribute_write(words) || (source.spoken && (words.front() == "summon" || words.front() == "item")))) &&
                          !(source.live && words.front() == "setblock") &&
                          !(source.spoken && (words.front() == "setblock" || words.front() == "fill" ||
                                              words.front() == "tellraw" || words.front() == "title")) &&
                          !(source.sender.allowed && source.allow_spawnpoint && words.front() == "setworldspawn") &&
                          !(source.sender.allowed && source.allow_transport &&
                            (words.front() == "tp" || words.front() == "teleport" || (source.spoken && words.front() == "rotate"))) &&
                          !(source.sender.allowed && geometry::local_placement(words))))
        return std::unexpected("Expected function, execute or place template.");
    if (!valid_dimension(static_cast<std::uint8_t>(source.level))) return std::unexpected("Unknown execution dimension.");
    const auto& bundle = source.bundle;
    if (!bundle.rules || (index_ && (index_->rules != bundle.rules->id || index_->protocol != bundle.protocol ||
                                     index_->fingerprint != source.fingerprint)))
        return std::unexpected("Function data does not match the active world.");
    const Index empty;
    const auto& index = index_ ? *index_ : empty;
    auto parsed = parse_step(command, words, bundle, index.ids, index.models, source.packs, source.components, source.item_error,
                             source.scripted, source.permission, source.live || source.item_error,
                             source.spoken && source.sender.allowed && !source.block_source, source.allow_operations);
    if (!parsed) return std::unexpected(std::format("Invalid command ({}).", parsed.error()));
    const auto root = std::make_shared<const Step>(std::move(*parsed));
    // Only the call of a function's line fails, and not the line.
    if (const auto* call = std::get_if<std::size_t>(&root->action); call && !source.scripted) {
        if (*call >= index.programs.size()) return std::unexpected("Invalid command (references an unknown function).");
        const auto& program = index.programs[*call];
        if (!program.error.empty() && !(source.spoken && program.forbidden))
            return std::unexpected(std::format("Function {} disabled ({}).", words.back(), program.error));
    }
    for (const auto& modifier : root->modifiers) {
        const auto* test = function_test(modifier);
        if (!test || source.scripted || test->id >= index.programs.size()) continue;
        const auto& program = index.programs[test->id];
        if (!program.error.empty() && !(source.spoken && program.forbidden)) return std::unexpected(std::format("Function {} disabled ({}).", program.name, program.error));
    }
    return run({root, words.back()}, source, queue);
}

} // namespace circuit::server
