// SPDX-License-Identifier: AGPL-3.0-only
#include "operation_line.hpp"
#include "block_argument.hpp"
#include "command_target.hpp"
#include "entity_selector.hpp"
#include "registries.hpp"
#include <circuit/data/packs.hpp>
#include <circuit/evidence/content.hpp>
#include <circuit/evidence/trace_format.hpp>
#include <circuit/gameplay/block.hpp>
#include <circuit/gameplay/world_types.hpp>
#include <circuit/protocol/content.hpp>
#include <algorithm>
#include <charconv>
#include <map>
#include <set>

namespace circuit::server {
using namespace contracts;
namespace {

struct Root {
    std::string_view name;
    std::uint8_t permission;
};
constexpr Root roots[]{
    {"clone", 2}, {"damage", 2}, {"enchant", 2}, {"fillbiome", 2}, {"random", 0},
    {"ride", 2}, {"schedule", 2}, {"spreadplayers", 2}, {"tag", 2},
};

// The states of the whole block registry by block, read once: a function can
// name a filter in every line.
struct RegistryState {
    std::uint32_t state{};
    std::vector<std::pair<std::string_view, std::string_view>> properties;
};
using RegistryStates = std::map<std::string, std::vector<RegistryState>, std::less<>>;
const RegistryStates& registry_states() {
    static const auto all = [] {
        static std::set<std::string, std::less<>> words;
        RegistryStates out;
        for (std::uint32_t state = 1; state <= gameplay::registry_state_count(); ++state) {
            const auto spec = evidence::parse_state(gameplay::block_notation(gameplay::BlockState::registered(state)));
            if (!spec) continue;
            auto& entry = out[spec->id].emplace_back(state);
            for (const auto& [name, value] : spec->properties)
                entry.properties.emplace_back(*words.insert(name).first, *words.insert(value).first);
        }
        return out;
    }();
    return all;
}

class Parser {
public:
    Parser(std::string_view text, std::size_t start, const VersionBundle& bundle, const data::DataPacks* packs,
           std::uint8_t permission)
        : in(text, start), bundle(bundle), packs(packs), permission(permission) {}

    CommandReader in;
    const VersionBundle& bundle;
    const data::DataPacks* packs;
    std::uint8_t permission;
    OperationLine line;

    void run() {
        const auto root = in.token();
        if (root == "tag") tag();
        else if (root == "random") random();
        else if (root == "schedule") schedule();
        else if (root == "ride") ride();
        else if (root == "enchant") enchant();
        else if (root == "damage") damage();
        else if (root == "attribute") attribute();
        else if (root == "clone") clone();
        else if (root == "fillbiome") fill_biome();
        else if (root == "spreadplayers") spread();
        else if (root == "place") place();
        else if (root == "setblock") set_block();
        else if (root == "fill") fill();
        else in.fail("command.unknown.command", {}, std::size_t{0});
    }

private:
    [[nodiscard]] bool modern() const { return bundle.protocol == 772; }

    void actor(bool several) {
        in.need();
        const auto start = in.cursor();
        const auto token = in.target();
        if (!in.ok()) return;
        const auto* tables = protocol::ContentTables::for_protocol(bundle.protocol);
        if (!tables) return in.fail("argument.entity.invalid", {}, start);
        if (auto fault = selector::check(token, *tables, several)) {
            std::vector<CommandArgument> detail;
            if (!fault->detail.empty()) detail.emplace_back(std::move(fault->detail));
            if (!fault->expected.empty()) detail.emplace_back(std::move(fault->expected));
            return in.fail(std::string(fault->key), std::move(detail), fault->whole ? 0 : start + fault->offset);
        }
        line.targets.emplace_back(token);
        line.several |= several;
    }

    void position() {
        in.need();
        if (!in.ok()) return;
        auto& axes = line.positions.emplace_back();
        const auto start = in.cursor();
        for (std::size_t i = 0; i < 3; ++i) {
            if (i && (in.cursor() >= in.text().size() || !in.more())) return in.fail("argument.pos3d.incomplete", {}, start);
            axis(axes[i], start, axes[0]);
            if (!in.ok()) return;
        }
    }

    void column() {
        in.need();
        const auto start = in.cursor();
        for (std::size_t i = 0; i < 2 && in.ok(); ++i) {
            if (i && (in.cursor() >= in.text().size() || !in.more())) return in.fail("argument.pos2d.incomplete", {}, start);
            if (in.ok() && in.peek().starts_with('^')) return in.fail("argument.pos.mixed", {}, start);
            axis(line.center[i], start, {}, true);
        }
    }

    // One axis is a number, or a number behind ~ or ^. The three axes of a
    // position are local together or not at all.
    void axis(std::string& out, std::size_t start, std::string_view first, bool fraction = false) {
        const auto at = in.cursor();
        const auto text = in.token();
        if (text.empty()) return in.fail("argument.pos.missing.int", {}, at);
        const bool local = text.front() == '^', relative = local || text.front() == '~';
        if (!first.empty() && local != first.starts_with('^')) return in.fail("argument.pos.mixed", {}, at);
        const auto digits = relative ? text.substr(1) : text;
        if (!digits.empty()) {
            double value{};
            const auto [end, error] = std::from_chars(digits.data(), digits.data() + digits.size(), value);
            if (error != std::errc{} || end != digits.data() + digits.size())
                return in.fail(relative || fraction ? "argument.pos.missing.double" : "argument.pos.missing.int", {}, at);
            if (!relative && !fraction && digits.contains('.')) return in.fail("parsing.int.invalid", {std::string(digits)}, at);
        }
        (void)start;
        out = text;
    }

    void tag() {
        actor(true);
        in.need();
        const auto verb = in.literal({"add", "list", "remove"});
        if (verb == 1) {
            line.read = OperationLine::Read::list_tags;
            return in.finish();
        }
        in.need();
        EditTags op;
        op.remove = verb == 2;
        op.name = in.word();
        in.finish();
        if (!in.ok()) return;
        if (op.name.empty()) return in.fail("command.expected.separator");
        line.operation = std::move(op);
    }

    void random() {
        using Kind = RandomAction::Kind;
        in.need();
        const auto start = in.cursor();
        const auto verb = in.literal({"value", "roll", "reset"});
        if (!in.ok()) return;
        RandomAction op;
        if (verb == 2) {
            if (permission < 2) return in.fail("command.unknown.argument", {}, start);
            in.need();
            const bool all = in.ok() && in.peek() == "*";
            op.kind = all ? Kind::reset_all : Kind::reset;
            if (all) (void)in.token();
            else if (auto id = in.identifier()) op.sequence = std::move(*id);
            if (in.more()) {
                auto& seed = op.seed.emplace();
                seed.salt = in.integer().value_or(0);
                if (in.more()) seed.world_seed = in.boolean().value_or(true);
                if (in.more()) seed.sequence_id = in.boolean().value_or(true);
            }
        } else {
            op.kind = verb == 1 ? Kind::roll : Kind::value;
            in.need();
            const auto range = in.range();
            if (in.more()) {
                if (permission < 2) return in.fail("command.unknown.argument");
                if (auto id = in.identifier()) op.sequence = std::move(*id);
            }
            if (range) {
                op.first = range->low.value_or(INT32_MIN);
                op.last = range->high.value_or(INT32_MAX);
                const auto span = std::int64_t{op.last} - op.first;
                if (!span) line.refusal = CommandFailure{"commands.random.error.range_too_small"};
                else if (span >= INT32_MAX) line.refusal = CommandFailure{"commands.random.error.range_too_large"};
            }
        }
        in.finish();
        if (!in.ok()) return;
        if (op.sequence.size() > max_operation_name) return in.fail("argument.id.invalid");
        line.operation = std::move(op);
    }

    void schedule() {
        in.need();
        const auto verb = in.literal({"clear", "function"});
        in.need();
        if (!in.ok()) return;
        if (verb == 0) {
            const auto start = in.cursor();
            line.typed = in.text().substr(start);
            ClearSchedule op;
            std::string_view id = line.typed;
            op.tag = id.starts_with('#');
            if (op.tag) id.remove_prefix(1);
            CommandReader name(id);
            auto full = name.identifier();
            // Any text is accepted. What cannot name a function matches none.
            if (!full || name.cursor() != id.size() || full->size() > max_operation_name || !id.contains(':'))
                line.refusal = CommandFailure{"commands.schedule.cleared.failure", {line.typed}};
            else op.id = std::move(*full);
            if (line.refusal) op.id = "minecraft:";
            line.operation = std::move(op);
            return;
        }
        ScheduleFunction op;
        op.tag = in.peek().starts_with('#');
        if (op.tag) in.skip(1);
        if (auto id = in.identifier()) op.id = std::move(*id);
        in.need();
        op.delay = in.time().value_or(0);
        if (in.more()) op.append = in.literal({"append", "replace"}) == 0;
        in.finish();
        if (!in.ok()) return;
        if (op.id.size() > max_operation_name) return in.fail("argument.id.invalid");
        line.typed = op.id;
        line.operation = std::move(op);
    }

    void ride() {
        actor(false);
        in.need();
        const auto verb = in.literal({"dismount", "mount"});
        if (verb == 1) actor(false);
        in.finish();
        if (in.ok()) line.operation = RideAction{};
    }

    std::string resource(std::string_view registry) {
        auto id = in.identifier();
        if (!id) return {};
        const auto known = [&] {
            if (packs && packs->external(registry.substr(registry.find(':') + 1), *id)) return true;
            if (registry == "minecraft:enchantment") return std::ranges::contains(enchantment_registry().entries, *id);
            const auto* registries = synced_registries(bundle.schema.registries);
            return registries && registry_index(*registries, registry, *id).has_value();
        }();
        if (known) return std::move(*id);
        in.fail("argument.resource.not_found", {std::move(*id), std::string(registry)});
        return {};
    }

    void enchant() {
        actor(true);
        in.need();
        EnchantAction op;
        op.enchantment = resource("minecraft:enchantment");
        if (in.more()) op.level = in.integer(0).value_or(1);
        in.finish();
        if (in.ok()) line.operation = std::move(op);
    }

    void attribute() {
        using enum SetAttribute::Write;
        actor(false);
        in.need();
        SetAttribute op;
        if (auto id = in.identifier()) {
            const auto key = attribute_key(*id);
            if (!key || !attribute_exists(*key, bundle.protocol))
                return in.fail("argument.resource.not_found", {std::move(*id), std::string("minecraft:attribute")});
            op.attribute = *key;
        }
        in.need();
        const bool base = in.literal({"base", "modifier"}) == 0;
        in.need();
        const auto verb = base ? in.literal({"set", "reset"}) : in.literal({"add", "remove"});
        op.write = static_cast<SetAttribute::Write>(verb + (base ? 0 : 2));
        if (op.write != base_reset) in.need();
        if (!base && in.ok()) {
            const auto at = in.cursor();
            if (auto id = in.identifier()) op.modifier = std::move(*id);
            if (op.modifier.size() > SavedAttributes::max_id) return in.fail("argument.id.invalid", {}, at);
            if (op.write == modifier_add) in.need();
        }
        if (op.write == base_set || op.write == modifier_add) op.amount = in.real().value_or(0);
        if (op.write == modifier_add) {
            in.need();
            op.operation = static_cast<AttributeOperation>(
                in.literal({"add_value", "add_multiplied_base", "add_multiplied_total"}));
        }
        in.finish();
        if (in.ok()) line.operation = std::move(op);
    }

    void damage() {
        actor(false);
        in.need();
        DamageAction op;
        op.amount = in.decimal(0).value_or(0);
        op.type = "minecraft:generic";
        if (in.more()) {
            op.type = resource("minecraft:damage_type");
            if (in.more()) {
                if (in.literal({"at", "by"}) == 0) position();
                else {
                    actor(false);
                    if (in.more()) {
                        (void)in.literal({"from"});
                        actor(false);
                    }
                }
            }
        }
        in.finish();
        if (in.ok()) line.operation = std::move(op);
    }

    void clone() {
        CloneAction op;
        const auto dimension = [&](std::string_view word, std::string& out) {
            if (!in.ok() || in.peek() != word) return;
            (void)in.token();
            in.need();
            if (auto id = in.identifier()) out = std::move(*id);
            in.need();
        };
        in.need();
        dimension("from", line.dimensions[0]);
        if (!in.ok()) return;
        in.back();
        position();
        position();
        in.need();
        dimension("to", line.dimensions[1]);
        if (!in.ok()) return;
        in.back();
        position();
        using Mask = CloneAction::Mask;
        using Mode = CloneAction::Mode;
        if (in.more()) {
            auto verb = modern() ? in.literal({"replace", "masked", "filtered", "strict"})
                                 : in.literal({"replace", "masked", "filtered"});
            if (in.ok() && verb == 3) {
                op.strict = true;
                verb = in.more() ? in.literal({"replace", "masked", "filtered"}) : 0;
            }
            if (in.ok()) op.mask = static_cast<Mask>(verb);
            if (op.mask == Mask::filtered) {
                in.need();
                block_filter(op.filter);
            }
            if (in.more()) {
                static constexpr Mode modes[]{Mode::force, Mode::move, Mode::normal};
                if (const auto mode = in.literal({"force", "move", "normal"}); mode < 3) op.mode = modes[mode];
            }
        }
        in.finish();
        if (in.ok()) line.operation = std::move(op);
    }

    // Resolve states at parse time. Only the live world can inspect contents.
    void block_filter(StateFilter& out, bool fill = false) {
        if (!in.ok()) return;
        const auto start = in.cursor();
        const auto* tables = protocol::ContentTables::for_protocol(bundle.protocol);
        const auto pattern = tables ? read_block(in, *tables, packs, true) : std::nullopt;
        if (!pattern) return;
        if (pattern->data) {
            if (!fill) return in.refuse("Block data is not supported in this filter.");
            line.filter_data = *pattern->data;
        }
        std::vector<std::uint32_t> states;
        for (const auto& id : pattern->blocks) {
            const auto block = registry_states().find(id);
            if (block == registry_states().end()) continue;
            for (const auto& [state, properties] : block->second)
                if (std::ranges::all_of(pattern->properties, [&](const auto& p) {
                        const auto found = std::ranges::find(properties, p.first, [](const auto& q) { return q.first; });
                        return found != properties.end() && found->second == p.second;
                    })) states.push_back(state);
        }
        std::ranges::sort(states);
        const auto [last, end] = std::ranges::unique(states);
        states.erase(last, end);
        const auto filter = StateFilter::of(states);
        if (!filter) return in.fail("argument.block.id.invalid", {pattern->id}, start);
        out = *filter;
    }

    std::uint32_t block_state(bool contents = false) {
        in.need();
        const auto start = in.cursor();
        const auto* tables = protocol::ContentTables::for_protocol(bundle.protocol);
        const auto block = tables ? read_block(in, *tables, packs, false) : std::nullopt;
        if (!block) return 0;
        const auto id = tables->state_id(block->id, block->properties);
        const auto full = id ? tables->notation(*id) : std::nullopt;
        const auto* mapping = evidence::ContentMapping::for_game_version(bundle.schema.content_release);
        std::optional<gameplay::BlockState> state;
        if (full && mapping)
            if (const auto known = mapping->block(*full)) state = *known;
        if (!state) return in.fail("argument.block.id.invalid", {block->id}, start), 0;
        // Data means nothing to a block that stores none.
        if (block->data && (state->is(gameplay::BlockType::other) || gameplay::has_block_entity(state->type()))) {
            if (!contents) return in.refuse("This block data is not supported here."), 0;
            line.contents = *block->data;
            // The saved form names the block entity. The command already
            // names it in the state and can omit the item namespace.
            using protocol::nbt::Tag;
            using protocol::nbt::TagType;
            if (block->id.ends_with("_sign"))
                line.contents->set("id", Tag::string(block->id.ends_with("_hanging_sign") ? "minecraft:hanging_sign" : "minecraft:sign"));
            else if (block->id == "minecraft:decorated_pot" || block->id == "minecraft:jukebox" || block->id == "minecraft:end_gateway" ||
                     state->is(gameplay::BlockType::beacon) || state->is(gameplay::BlockType::lectern))
                line.contents->set("id", Tag::string(block->id));
            else if (gameplay::hive_block(*state)) {
                line.contents->set("id", Tag::string("minecraft:beehive"));
                // A command can leave out what every occupant is.
                const auto* bees = line.contents->find("bees");
                if (bees && bees->type() == TagType::list && bees->element() == TagType::compound) {
                    auto named = Tag::list(TagType::compound);
                    for (auto entry : bees->items()) {
                        const auto* data = entry.find("entity_data");
                        if (!data || data->type() == TagType::compound) {
                            auto bee = data ? *data : Tag::compound();
                            const auto* name = bee.find("id");
                            if (!name || (name->type() == TagType::string && name->text() == "bee")) bee.set("id", Tag::string("minecraft:bee"));
                            entry.set("entity_data", std::move(bee));
                        }
                        named.push(std::move(entry));
                    }
                    line.contents->set("bees", std::move(named));
                }
            } else if (gameplay::is_container(state->type())) {
                // Every color of shulker box has one kind of block entity.
                line.contents->set("id", Tag::string(state->is(gameplay::BlockType::shulker_box) ? "minecraft:shulker_box" : block->id));
                // The old release reads an omitted last slot as zero when
                // loading a shelf. A shelf placed without data starts at -1.
                if (bundle.protocol == 769 && state->is(gameplay::BlockType::chiseled_bookshelf) &&
                    !line.contents->find("last_interacted_slot"))
                    line.contents->set("last_interacted_slot", Tag::int_(0));
                const auto* items = line.contents->find("Items");
                if (items && items->type() == TagType::list && items->element() == TagType::compound) {
                    auto named = Tag::list(TagType::compound);
                    for (auto entry : items->items()) {
                        const auto* name = entry.find("id");
                        if (name && name->type() == TagType::string && !name->text().contains(':'))
                            entry.set("id", Tag::string("minecraft:" + name->text()));
                        if (!entry.find("count")) entry.set("count", Tag::int_(1));
                        named.push(std::move(entry));
                    }
                    line.contents->set("Items", std::move(named));
                }
            }
            for (const auto* slot : {"RecordItem", "Book"})
                if (const auto* stack = line.contents->find(slot); stack && stack->type() == TagType::compound && stack->find("id")) {
                    auto full = *stack;
                    if (const auto* name = full.find("id"); name->type() == TagType::string && !name->text().contains(':'))
                        full.set("id", Tag::string("minecraft:" + name->text()));
                    if (!full.find("count")) full.set("count", Tag::int_(1));
                    line.contents->set(slot, std::move(full));
                }
        }
        return state->raw();
    }

    // One of the names of a rotation or mirror. Any word can stand there, and
    // an unknown one is read to its end.
    std::size_t choice(std::initializer_list<std::string_view> names) {
        const auto text = in.word();
        const auto found = std::ranges::find(names, text);
        if (in.ok() && found == names.end()) in.fail("argument.enum.invalid", {std::string(text)});
        return static_cast<std::size_t>(found - names.begin());
    }

    void place() {
        OperationLine::Placement op;
        in.need();
        op.kind = static_cast<OperationLine::Placement::Kind>(in.literal({"feature", "jigsaw", "structure", "template"}));
        in.need();
        if (auto id = in.identifier()) op.id = std::move(*id);
        if (op.kind == OperationLine::Placement::Kind::jigsaw) {
            in.need();
            if (auto id = in.identifier()) op.target = std::move(*id);
            in.need();
            op.depth = in.integer(1, 20).value_or(1);
        }
        if (in.more()) {
            in.back();
            position();
        }
        if (op.kind == OperationLine::Placement::Kind::model && !line.positions.empty()) {
            if (in.more()) op.rotation = static_cast<editor::Rotation>(choice({"none", "clockwise_90", "180", "counterclockwise_90"}) & 3);
            if (in.more()) op.mirror = static_cast<editor::Mirror>(choice({"none", "left_right", "front_back"}) % 3);
            if (in.more()) op.integrity = in.decimal(0, 1).value_or(1);
            if (in.more()) op.seed = in.integer().value_or(0);
            if (modern() && in.more()) op.strict = in.literal({"strict"}) == 0;
        }
        in.finish();
        if (in.ok()) line.placement = std::move(op);
    }

    void set_block() {
        using enum FillBlocks::Mode;
        FillBlocks op;
        op.single = true;
        position();
        op.state = block_state(true);
        if (in.more()) {
            static constexpr FillBlocks::Mode modes[]{destroy, keep, replace, replace};
            const auto word = modern() ? in.literal({"destroy", "keep", "replace", "strict"}) : in.literal({"destroy", "keep", "replace"});
            if (in.ok()) op.mode = modes[word];
            op.strict = word == 3;
        }
        in.finish();
        if (in.ok()) line.operation = std::move(op);
    }

    void fill() {
        using enum FillBlocks::Mode;
        FillBlocks op;
        position();
        position();
        op.state = block_state();
        if (in.more()) {
            static constexpr FillBlocks::Mode modes[]{outline, hollow, destroy, replace};
            const auto last = in.peek();
            if (last == "keep") {
                (void)in.token();
                op.mode = keep;
            } else {
                auto word = last == "replace" ? in.literal({"replace"}) + 4 :
                    modern() ? in.literal({"outline", "hollow", "destroy", "strict"}) : in.literal({"outline", "hollow", "destroy"});
                if (word == 4 && in.more()) {
                    op.filtered = true;
                    block_filter(op.filter, true);
                    // 1.21.8 lets a mode follow the filter.
                    word = modern() && in.more() ? in.literal({"outline", "hollow", "destroy", "strict"}) : 3;
                    op.strict = in.ok() && word == 3 && in.cursor() && in.text().substr(0, in.cursor()).ends_with(" strict");
                } else op.strict = word == 3;
                if (in.ok() && word < 4) op.mode = modes[word];
            }
        }
        in.finish();
        if (in.ok()) line.operation = std::move(op);
    }

    void fill_biome() {
        position();
        position();
        in.need();
        FillBiome op;
        constexpr std::string_view registry = "minecraft:worldgen/biome";
        op.biome = resource(registry);
        if (in.more()) {
            (void)in.literal({"replace"});
            in.need();
            op.filtered = true;
            if (in.ok() && in.peek().starts_with('#')) {
                in.skip(1);
                if (const auto id = in.identifier()) {
                    const auto* members = packs ? packs->tag("worldgen/biome", *id) : nullptr;
                    if (!members) in.fail("argument.resource_tag.not_found", {*id, std::string(registry)});
                    else op.filter = *members;
                }
            } else op.filter.push_back(resource(registry));
            std::ranges::sort(op.filter);
            const auto repeated = std::ranges::unique(op.filter);
            op.filter.erase(repeated.begin(), repeated.end());
        }
        in.finish();
        if (!in.ok()) return;
        if (op.filter.size() > max_biome_filters) return in.fail("command.unknown.argument");
        line.operation = std::move(op);
    }

    void spread() {
        column();
        SpreadPlayers op;
        in.need();
        op.distance = in.decimal(0).value_or(0);
        in.need();
        op.range = in.decimal(1).value_or(1);
        in.need();
        if (in.ok() && in.peek() == "under") {
            (void)in.token();
            in.need();
            op.below = in.integer();
            in.need();
        }
        op.teams = in.boolean().value_or(false);
        actor(true);
        in.finish();
        if (in.ok()) line.operation = std::move(op);
    }
};
} // namespace

bool operation_command(std::string_view root) noexcept { return std::ranges::contains(roots, root, &Root::name); }

bool attribute_write(std::span<const std::string_view> args) noexcept {
    return args.size() > 4 && args[0] == "attribute" &&
        ((args[3] == "base" && (args[4] == "set" || args[4] == "reset")) ||
         (args[3] == "modifier" && (args[4] == "add" || args[4] == "remove")));
}

std::uint8_t operation_permission(std::string_view root) noexcept {
    const auto* found = std::ranges::find(roots, root, &Root::name);
    return found == std::end(roots) ? 4 : found->permission;
}

std::expected<OperationLine, CommandFailure> parse_operation(std::string_view text, std::size_t start,
                                                             const VersionBundle& bundle, const data::DataPacks* packs,
                                                             std::uint8_t permission) {
    Parser parser(text, start, bundle, packs, permission);
    parser.run();
    if (parser.in.failure()) return std::unexpected(*parser.in.failure());
    return std::move(parser.line);
}
} // namespace circuit::server
