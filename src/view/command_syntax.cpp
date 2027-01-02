// SPDX-License-Identifier: AGPL-3.0-only
#include "command_syntax.hpp"
#include "command_node.hpp"
#include "effect_options.hpp"
#include "../server/block_argument.hpp"
#include "../server/entity_selector.hpp"
#include "../server/item_predicate.hpp"
#include "../server/nbt_path.hpp"
#include "../server/item_argument.hpp"
#include "../server/registries.hpp"
#include "../server/score_criterion.hpp"
#include "../server/snbt.hpp"
#include "title.hpp"
#include <circuit/contracts/saved_attributes.hpp>
#include <circuit/data/packs.hpp>
#include <circuit/gameplay/effects.hpp>
#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>

namespace circuit::view {
using namespace contracts;
using menu_detail::Node;
using server::CommandFailure;
using server::CommandReader;
namespace {
// The argument types in the order of their numbers in 1.21.4. 1.21.8 adds three in between.
enum class Kind : std::int32_t {
    boolean, decimal, wide, integer, longer, string, entity, profile, block_pos, column, vec3, vec2, block, block_filter, stack, stack_filter,
    color, component, style, message, compound, tag, path, objective, criteria, operation, particle, angle, rotation, display, holder, axes, team,
    slot, slots, id, function, anchor, range, decimal_range, dimension, mode, time, resource_or_tag, resource_or_tag_key, resource, resource_key,
    mirror, turn, heightmap, loot_table, predicate, modifier, uuid, hex_color, selection, dialog
};

Kind kind_of(const Node& node, bool modern) {
    const auto id = node.recorded ? node.recorded->id : static_cast<std::int32_t>(node.parser);
    if (!modern || id < 17) return static_cast<Kind>(id);
    if (id == 17) return Kind::hex_color;
    if (id == 48) return Kind::selection;
    if (id == 55) return Kind::dialog;
    return static_cast<Kind>(id - (id < 48 ? 1 : id == 56 ? 3 : 2));
}

// Properties as the tree packet carries them: a byte of flags, then the bounds that are present.
struct Properties {
    std::span<const std::byte> bytes;
    template <class T> T take() {
        std::uint64_t bits{};
        for (std::size_t i = 0; i < sizeof(T) && !bytes.empty(); ++i, bytes = bytes.subspan(1)) bits = bits << 8 | std::to_integer<std::uint8_t>(bytes.front());
        if constexpr (std::is_same_v<T, float>) return std::bit_cast<float>(static_cast<std::uint32_t>(bits));
        else if constexpr (std::is_same_v<T, double>) return std::bit_cast<double>(bits);
        else return static_cast<T>(bits);
    }
    std::string text() {
        const auto size = take<std::uint8_t>();
        std::string out;
        for (std::uint8_t i = 0; i < size; ++i) out += static_cast<char>(take<std::uint8_t>());
        return out;
    }
};

class Walk {
public:
    Walk(const CommandHelp& help, std::string_view text, const SyntaxContext& context)
        : nodes_(help.nodes), text_(text), at_(context), modern_(context.bundle.protocol == 772) {}

    std::optional<CommandFailure> run() {
        const auto end = follow(nodes_.front(), 0);
        if (unsure_) return {};
        if (end.at < text_.size()) {
            if (end.failures.size() == 1) return end.failures.front();
            return CommandFailure{end.at ? "command.unknown.argument" : "command.unknown.command", {}, end.at};
        }
        if (end.executable) return {};
        return CommandFailure{"command.unknown.command", {}, end.at};
    }

private:
    struct End {
        std::size_t at{};
        bool executable{};
        std::vector<CommandFailure> failures{};
        [[nodiscard]] bool clean(std::size_t size) const { return at >= size && failures.empty(); }
    };

    End follow(const Node& node, std::size_t at) {
        End here{at, (node.flags & 4) != 0};
        std::optional<End> best;
        const auto word = text_.substr(at, std::min(text_.find(' ', at), text_.size()) - at);
        std::vector<const Node*> candidates;
        for (const auto index : node.children)
            if (nodes_[index].name == word && literal(nodes_[index])) candidates = {&nodes_[index]};
        if (candidates.empty())
            for (const auto index : node.children)
                if (!literal(nodes_[index])) candidates.push_back(&nodes_[index]);
        for (const auto* child : candidates) {
            CommandReader in(text_, at);
            if (literal(*child)) in.skip(word.size());
            else argument(in, *child);
            if (unsure_) return here;
            if (in.ok() && in.cursor() < text_.size() && text_[in.cursor()] != ' ') in.fail("command.expected.separator");
            if (!in.ok()) {
                here.failures.push_back(*in.failure());
                continue;
            }
            End found{in.cursor(), (child->flags & 4) != 0};
            const auto further = next(*child);
            if (const auto rest = text_.size() - in.cursor(); rest >= (further ? 1u : 2u)) {
                found = follow(further ? *further : *child, in.cursor() + 1);
                if (unsure_ || further) return found;
            }
            if (!best || (found.at >= text_.size()) > (best->at >= text_.size()) ||
                ((found.at >= text_.size()) == (best->at >= text_.size()) && found.failures.empty() > best->failures.empty()))
                best = std::move(found);
        }
        return best ? std::move(*best) : here;
    }

    // Where the command goes on behind a node that leads elsewhere.
    [[nodiscard]] const Node* next(const Node& node) const {
        if (node.redirect >= 0) return &nodes_[node.redirect];
        // 1.21.4 sends "execute if blocks ... all" as the last word of "forceload remove all", which leads nowhere.
        if (modern_ || node.name != "all" || !text_.starts_with("execute ")) return nullptr;
        for (const auto index : nodes_.front().children)
            if (nodes_[index].name == "execute") return &nodes_[index];
        return nullptr;
    }

    static bool literal(const Node& node) { return node.parser == menu_detail::Parser::literal; }

    void argument(CommandReader& in, const Node& node) {
        Properties properties{node.recorded ? std::span<const std::byte>(node.recorded->properties) : std::span<const std::byte>{}};
        const auto start = in.cursor();
        switch (kind_of(node, modern_)) {
        case Kind::boolean: (void)in.boolean(); return;
        case Kind::integer: {
            const auto bounds = properties.take<std::uint8_t>();
            const auto low = bounds & 1 ? properties.take<std::int32_t>() : INT32_MIN;
            (void)in.integer(low, bounds & 2 ? properties.take<std::int32_t>() : INT32_MAX);
            return;
        }
        case Kind::decimal: {
            const auto bounds = properties.take<std::uint8_t>();
            const auto low = bounds & 1 ? properties.take<float>() : -std::numeric_limits<float>::max();
            (void)in.decimal(low, bounds & 2 ? properties.take<float>() : std::numeric_limits<float>::max());
            return;
        }
        case Kind::wide: {
            const auto bounds = properties.take<std::uint8_t>();
            const auto low = bounds & 1 ? properties.take<double>() : -std::numeric_limits<double>::max();
            return wide(in, low, bounds & 2 ? properties.take<double>() : std::numeric_limits<double>::max());
        }
        case Kind::string: {
            const auto form = properties.take<std::uint8_t>();
            if (form == 2) return in.skip(text_.size() - start);
            if (form == 1 && start < text_.size() && (text_[start] == '"' || text_[start] == '\'')) return quoted(in);
            (void)in.word();
            return;
        }
        case Kind::message: return in.skip(text_.size() - start);
        case Kind::entity: {
            const auto flags = properties.take<std::uint8_t>();
            return actor(in, !(flags & 1), flags & 2);
        }
        case Kind::profile:
            if (text_.substr(start).starts_with('@')) {
                actor(in, true, true, false);
                // Here the sender may be any entity.
                if (in.ok() && text_.substr(start).starts_with("@s")) in.fail("argument.player.entities");
                return;
            }
            (void)in.token();
            return;
        case Kind::block_pos: return point(in, 3, true);
        case Kind::vec3: return point(in, 3, false);
        case Kind::column: return point(in, 2, true);
        case Kind::vec2: return point(in, 2, false);
        case Kind::rotation: {
            if (start >= text_.size()) return in.fail("argument.rotation.incomplete");
            for (int i = 0; i < 2; ++i) {
                if (i) {
                    if (in.cursor() >= text_.size() || text_[in.cursor()] != ' ') return in.fail("argument.rotation.incomplete", {}, start);
                    in.skip(1);
                }
                if (text_.substr(in.cursor()).starts_with('^')) return in.fail("argument.pos.mixed");
                axis(in, false);
                if (!in.ok()) return;
            }
            return;
        }
        case Kind::angle: {
            if (start >= text_.size()) return in.fail("argument.angle.incomplete");
            if (text_[start] == '^') return in.fail("argument.pos.mixed");
            if (text_[start] == '~') in.skip(1);
            if (in.cursor() < text_.size() && text_[in.cursor()] != ' ') (void)in.decimal(-std::numeric_limits<float>::max(), std::numeric_limits<float>::max());
            else if (in.cursor() == start) in.fail("parsing.float.expected");
            return;
        }
        case Kind::block:
        case Kind::block_filter: (void)server::read_block(in, at_.tables, at_.packs, kind_of(node, modern_) == Kind::block_filter); return;
        case Kind::stack: {
            const auto item = server::item_argument(text_.substr(start), at_.tables, *at_.codec, at_.components ? *at_.components : no_components);
            if (item) return in.skip(item->consumed);
            if (item.error().kind == server::ItemArgumentError::unknown_item) {
                auto name = in.identifier();
                const bool nothing = name == "minecraft:air" && (in.cursor() >= text_.size() || text_[in.cursor()] == ' ');
                if (name && !nothing) in.fail("argument.item.id.invalid", {std::move(*name)}, start);
                return;
            }
            if (auto failure = item.error().failure; !failure.key.empty()) {
                if (!failure.cursor) return in.refuse(std::move(failure.key), std::move(failure.arguments));
                return in.fail(std::move(failure.key), std::move(failure.arguments), *failure.cursor + start);
            }
            return components(in, false);
        }
        case Kind::stack_filter: {
            std::size_t consumed{};
            const auto item = server::parse_item_filter(text_.substr(start), at_.tables, at_.components, consumed);
            if (!item) {
                const auto& reason = item.error();
                if (reason.key == "command.unknown.argument") return components(in, true);
                auto failure = reason.at(start);
                if (!failure.cursor) return in.refuse(std::move(failure.key), std::move(failure.arguments));
                return in.fail(std::move(failure.key), std::move(failure.arguments), failure.cursor);
            }
            in.skip(consumed);
            if (!item->bind(at_.packs, at_.components)) {
                if (item->tag.empty()) return doubt(); // a tag within a component
                in.fail("arguments.item.tag.unknown", {item->tag});
            }
            return;
        }
        case Kind::component: return spoken(in);
        case Kind::predicate: return element(in, "predicate");
        case Kind::modifier: return element(in, "item_modifier");
        case Kind::loot_table: return element(in, "loot_table");
        case Kind::dialog: return element(in, "dialog");
        case Kind::color: {
            const auto name = in.word();
            constexpr std::string_view colors[]{"black", "dark_blue", "dark_green", "dark_aqua", "dark_red", "dark_purple", "gold", "gray", "dark_gray",
                                                "blue", "green", "aqua", "red", "light_purple", "yellow", "white", "reset"};
            std::string plain(name);
            std::ranges::transform(plain, plain.begin(), [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; });
            if (!std::ranges::contains(colors, plain)) in.fail("argument.color.invalid", {std::string(name)});
            return;
        }
        case Kind::tag:
        case Kind::compound: {
            const auto value = literal_value(in);
            if (value && kind_of(node, modern_) == Kind::compound && value->type() != protocol::nbt::TagType::compound)
                in.fail("argument.nbt.expected.compound");
            return;
        }
        case Kind::path: {
            if (const auto path = server::nbt_path::parse(text_.substr(start))) return in.skip(path->back().prefix);
            return steps(in);
        }
        case Kind::objective:
        case Kind::team: (void)in.word(); return;
        case Kind::criteria: {
            const auto name = in.token();
            if (!server::valid_criterion(server::full_criterion(name), at_.bundle.protocol)) in.fail("argument.criteria.invalid", {std::string(name)}, start);
            return;
        }
        case Kind::display: {
            const auto name = in.word();
            constexpr std::string_view team = "sidebar.team.";
            if (name != "list" && name != "sidebar" && name != "below_name" &&
                (!name.starts_with(team) || !std::ranges::contains(contracts::team_colors, name.substr(team.size())) || name.ends_with(".reset")))
                in.fail("argument.scoreboardDisplaySlot.invalid", {std::string(name)});
            return;
        }
        case Kind::style: return style(in);
        case Kind::particle: {
            auto name = in.identifier();
            if (!name) return;
            if (!known_particle(at_.bundle.protocol, *name)) return in.fail("particle.notFound", {std::move(*name)});
            if (in.cursor() >= text_.size() || text_[in.cursor()] != '{') return;
            const auto options = literal_value(in);
            // What a particle needs in its options is not judged here.
            if (options && (options->type() != protocol::nbt::TagType::compound || !options->keys().empty())) doubt();
            return;
        }
        case Kind::hex_color: {
            const auto name = in.word();
            if (name.size() != 3 && name.size() != 6) return in.fail("argument.hexcolor.invalid", {std::string(name)});
            for (std::size_t i = 0; i < 3; ++i) {
                const auto pair = name.size() == 3 ? std::string(2, name[i]) : std::string(name.substr(i * 2, 2));
                if (pair.find_first_not_of("0123456789abcdefABCDEF") != pair.npos)
                    return in.fail("command.exception", {"For input string: \"" + pair + "\" under radix 16"});
            }
            return;
        }
        case Kind::selection: {
            const auto registry = properties.text();
            while (in.cursor() < text_.size() && std::string_view("abcdefghijklmnopqrstuvwxyz0123456789._-:/*?").contains(text_[in.cursor()])) in.skip(1);
            auto pattern = std::string(text_.substr(start, in.cursor() - start));
            if (!pattern.contains(':')) pattern.insert(0, "minecraft:");
            const auto* registries = server::synced_registries(at_.bundle.schema.registries);
            if (!registries) return doubt();
            const auto found = std::ranges::find(*registries, std::string_view(registry), &server::RegistryEntries::registry);
            const auto* added = at_.packs ? at_.packs->resources(registry.substr(registry.find(':') + 1)) : nullptr;
            const auto chosen = [&](std::string_view name) { return resembles(name, pattern); };
            if ((found == registries->end() || std::ranges::none_of(found->entries, chosen)) &&
                (!added || std::ranges::none_of(*added, chosen, [](const auto& entry) -> std::string_view { return entry.first; })))
                in.fail("argument.resource_selector.not_found", {std::move(pattern), registry});
            return;
        }
        case Kind::holder:
            if (text_.substr(start).starts_with('@')) return actor(in, properties.take<std::uint8_t>() & 1, false, false);
            (void)in.token();
            return;
        case Kind::operation: {
            const auto sign = in.token();
            constexpr std::string_view signs[]{"=", "+=", "-=", "*=", "/=", "%=", "<", ">", "><"};
            if (sign.empty() || !std::ranges::contains(signs, sign)) in.refuse("arguments.operation.invalid");
            return;
        }
        case Kind::axes: {
            std::array<bool, 3> seen{};
            while (in.ok() && in.cursor() < text_.size() && text_[in.cursor()] != ' ') {
                const auto c = text_[in.cursor()];
                in.skip(1);
                if (c < 'x' || c > 'z' || std::exchange(seen[static_cast<std::size_t>(c - 'x')], true)) in.fail("arguments.swizzle.invalid");
            }
            return;
        }
        case Kind::slot:
        case Kind::slots: {
            const auto name = in.token();
            const auto range = server::parse_item_slots(name, modern_);
            if (!range) return in.fail("slot.unknown", {std::string(name)});
            if (kind_of(node, modern_) == Kind::slot && range->first != range->last) in.fail("slot.only_single_allowed", {std::string(name)});
            return;
        }
        case Kind::function:
            if (text_.substr(start).starts_with('#')) in.skip(1);
            (void)in.identifier();
            return;
        case Kind::id:
        case Kind::dimension:
        case Kind::resource_key: (void)in.identifier(); return;
        case Kind::resource_or_tag_key:
            if (text_.substr(start).starts_with('#')) in.skip(1);
            (void)in.identifier();
            return;
        case Kind::resource: {
            const auto registry = properties.text();
            auto name = in.identifier();
            if (!name) return;
            const auto known = knows(registry, *name);
            if (!known) return doubt();
            if (!*known) in.fail("argument.resource.not_found", {std::move(*name), registry});
            return;
        }
        case Kind::resource_or_tag: {
            const auto registry = properties.text();
            const bool tag = text_.substr(start).starts_with('#');
            if (tag) in.skip(1);
            auto name = in.identifier();
            if (!name) return;
            if (tag) {
                const auto folder = registry.substr(registry.find(':') + 1);
                if (!at_.packs) return doubt();
                if (!at_.packs->tag(folder, *name)) in.fail("argument.resource_tag.not_found", {std::move(*name), registry});
                return;
            }
            const auto known = knows(registry, *name);
            if (!known) return doubt();
            if (!*known) in.fail("argument.resource.not_found", {std::move(*name), registry});
            return;
        }
        case Kind::anchor: {
            const auto name = in.word();
            if (name != "eyes" && name != "feet") in.fail("argument.anchor.invalid", {std::string(name)}, start);
            return;
        }
        case Kind::range: (void)in.range(); return;
        case Kind::mode: {
            const auto name = in.word();
            if (name != "survival" && name != "creative" && name != "adventure" && name != "spectator")
                in.fail("argument.gamemode.invalid", {std::string(name)});
            return;
        }
        case Kind::time: (void)in.time(properties.take<std::int32_t>()); return;
        case Kind::mirror: return choice(in, {"none", "left_right", "front_back"});
        case Kind::turn: return choice(in, {"none", "clockwise_90", "180", "counterclockwise_90"});
        case Kind::heightmap: return choice(in, {"world_surface", "ocean_floor", "motion_blocking", "motion_blocking_no_leaves"});
        default: return doubt();
        }
    }

    void doubt() { unsure_ = true; }

    static std::vector<server::CommandArgument> names(std::string name) {
        if (name.empty()) return {};
        return {std::move(name)};
    }

    void choice(CommandReader& in, std::initializer_list<std::string_view> names) {
        const auto name = in.word();
        if (!std::ranges::contains(names, name)) in.fail("argument.enum.invalid", {std::string(name)});
    }

    void quoted(CommandReader& in) {
        const auto start = in.cursor();
        const auto mark = text_[start];
        for (auto i = start + 1; i < text_.size(); ++i) {
            if (text_[i] == '\\') {
                if (++i == text_.size()) break;
                if (text_[i] != '\\' && text_[i] != mark) return in.fail("parsing.quote.escape", {std::string(1, text_[i])}, i);
            } else if (text_[i] == mark) return in.skip(i + 1 - start);
        }
        in.fail("parsing.quote.expected.end", {}, text_.size());
    }

    void wide(CommandReader& in, double low, double high) {
        const auto start = in.cursor();
        auto end = start;
        while (end < text_.size() && std::string_view("0123456789.-").contains(text_[end])) ++end;
        const auto digits = text_.substr(start, end - start);
        if (digits.empty()) return in.fail("parsing.double.expected");
        double value{};
        const auto [last, error] = std::from_chars(digits.data(), digits.data() + digits.size(), value);
        if (error == std::errc::invalid_argument || last != digits.data() + digits.size())
            return in.fail("parsing.double.invalid", {std::string(digits)});
        if (value < low) return in.fail("argument.double.low", {low, value});
        if (value > high) return in.fail("argument.double.big", {high, value});
        in.skip(digits.size());
    }

    // Most faults of the whole selector point at the command's first byte. Where a name may stand as well, they
    // point behind the selector.
    void actor(CommandReader& in, bool several, bool players, bool from_start = true) {
        const auto start = in.cursor();
        const auto token = in.target();
        if (auto fault = server::selector::check(token, at_.tables, several, players)) {
            std::vector<server::CommandArgument> detail;
            if (!fault->detail.empty()) detail.emplace_back(std::move(fault->detail));
            if (!fault->expected.empty()) detail.emplace_back(std::move(fault->expected));
            in.fail(std::string(fault->key), std::move(detail), !fault->whole ? start + fault->offset : from_start ? 0 : in.cursor());
        }
    }

    std::optional<protocol::nbt::Tag> literal_value(CommandReader& in) {
        auto value = server::snbt::read(text_, in.cursor(), modern_);
        if (!value) {
            auto& reason = value.error();
            return in.fail(std::move(reason.key), std::move(reason.arguments), reason.cursor), std::nullopt;
        }
        // A bare word gives back the blanks behind it.
        while (value->end > in.cursor() + 1 && text_[value->end - 1] == ' ') --value->end;
        in.skip(value->end - in.cursor());
        return std::move(value->tag);
    }

    // A text component. What is wrong inside one is only known for whole arguments.
    void spoken(CommandReader& in) {
        const auto start = in.cursor();
        const auto end = component_length(text_.substr(start), start, modern_);
        if (!end) return repeat(in, end.error());
        if (const auto read = written_component(text_.substr(start, *end), start, modern_); !read) return repeat(in, read.error());
        in.skip(*end);
    }

    // The style of a number, a component without its text.
    void style(CommandReader& in) {
        const auto start = in.cursor();
        if (!modern_) {
            const auto end = component_length(text_.substr(start), start, false);
            if (end) return text_.substr(start, *end) == "{}" ? in.skip(*end) : doubt();
            auto error = end.error();
            if (const auto* key = error.reason.find("translate"); key && key->text() == "argument.component.invalid" && error.reason.find("with"))
                error.reason.set("translate", protocol::nbt::Tag::string("argument.style.invalid"));
            return repeat(in, error);
        }
        const auto value = literal_value(in);
        if (!value) return;
        if (value->type() == protocol::nbt::TagType::string && value->text().find_first_of("\"\\") == std::string::npos)
            return in.fail("argument.style.invalid", {"Not a map: \"" + std::string(value->text()) + '"'}, start);
        if (value->type() != protocol::nbt::TagType::compound) return doubt();
        const auto* color = value->find("color");
        if (color && color->type() == protocol::nbt::TagType::string && !color->text().starts_with('#') &&
            (!std::ranges::contains(contracts::team_colors, color->text()) || color->text() == "reset"))
            return in.fail("argument.style.invalid", {"Invalid color name: " + std::string(color->text())}, start);
        if (!value->keys().empty()) doubt();
    }

    // Whether a name matches a pattern of * and ?.
    static bool resembles(std::string_view name, std::string_view pattern) {
        std::size_t i{}, j{}, star{pattern.npos}, kept{};
        while (i < name.size()) {
            if (j < pattern.size() && pattern[j] == '*') star = j++, kept = i;
            else if (j < pattern.size() && (pattern[j] == '?' || pattern[j] == name[i])) ++i, ++j;
            else if (star != pattern.npos) j = star + 1, i = ++kept;
            else return false;
        }
        return pattern.find_first_not_of('*', j) == pattern.npos;
    }

    void repeat(CommandReader& in, const command_feedback::CommandError& error) {
        const auto* key = error.reason.find("translate");
        if (!key || (key->text() == "argument.component.invalid" && !error.reason.find("with"))) return doubt();
        std::vector<server::CommandArgument> detail;
        if (const auto* with = error.reason.find("with"))
            for (const auto& item : with->items()) {
                if (item.type() != protocol::nbt::TagType::string) return doubt();
                detail.emplace_back(item.text());
            }
        in.fail(key->text(), std::move(detail), error.cursor);
    }

    // A registered element by its name, or one written out. The contents of the latter are not judged here.
    void element(CommandReader& in, std::string_view registry) {
        const auto start = in.cursor();
        auto id = in.identifier();
        const auto next = in.cursor() < text_.size() ? text_[in.cursor()] : ' ';
        if (!id || in.cursor() == start || next != ' ') {
            in = CommandReader(text_, start);
            const auto value = literal_value(in);
            if (!in.ok()) return;
            if (value->type() != protocol::nbt::TagType::string || registry == "dialog") return doubt();
            if (value->text().find_first_of("\"\\") != std::string::npos) return doubt();
            const auto text = '"' + std::string(value->text()) + '"';
            // Recorded (commands/talk_selected): an identifier with capitals.
            if (!modern_ && in.cursor() < text_.size() && text_[in.cursor()] == ':') return in.fail("argument.resource_or_id.invalid", {}, start);
            if (registry == "loot_table") return in.fail("argument.resource_or_id.failed_to_parse", {"Not a map: " + text});
            return in.fail("argument.resource_or_id.failed_to_parse",
                           {"Failed to parse either. First: Not a map: " + text + "; Second: Not a list: " + text});
        }
        const auto* known = at_.packs ? at_.packs->resources(registry) : nullptr;
        if (!known) return doubt();
        if (known->contains(*id)) return;
        const auto full = "minecraft:" + std::string(registry);
        if (modern_) in.fail("argument.resource_or_id.no_such_element", {*id, full});
        else in.fail("argument.resource_or_id.failed_to_parse", {"Failed to get element ResourceKey[" + full + " / " + *id + "]"});
    }

    // Finds the fault in the components behind an item. Values that are no such component stay open.
    void components(CommandReader& in, bool filter) {
        const auto next = [&] { return in.cursor() < text_.size() ? text_[in.cursor()] : '\0'; };
        const auto blank = [&] { while (next() == ' ') in.skip(1); };
        // The sub-grammar of filters lost its position in 1.21.4.
        const auto wants = [&](const char* what) {
            if (!filter) in.fail("parsing.expected", {what});
            else if (next()) doubt();
            else if (modern_) in.fail("argument.literal.incorrect", {what});
            else in.refuse("argument.literal.incorrect", {what});
        };
        if (next() == '*' && filter) in.skip(1);
        else (void)in.identifier();
        if (!in.ok() || next() != '[') return doubt();
        in.skip(1);
        blank();
        while (next() != ']') {
            const auto start = in.cursor();
            const bool removed = next() == '!';
            if (removed) in.skip(1);
            if (!filter && !next()) return wants("]");
            const auto name = in.identifier();
            if (!in.ok()) return;
            if (*name == "minecraft:") return in.fail("argument.id.invalid", {}, start + removed);
            const bool counted = filter && *name == "minecraft:count";
            if (!counted && !at_.codec->type_id(std::string_view(*name).substr(name->starts_with("minecraft:") ? 10 : 0))) {
                if (filter && next() == '~') return doubt();
                return in.fail("arguments.item.component.unknown", {*name}, filter ? in.cursor() : start + removed);
            }
            blank();
            if (!removed || filter) {
                if (!next()) return wants("=");
                if (next() == '=' || (filter && next() == '~')) {
                    in.skip(1);
                    blank();
                    const auto here = in.cursor();
                    const auto value = literal_value(in);
                    if (!value) return;
                    if (!filter && *name == "minecraft:damage" && value->type() == protocol::nbt::TagType::string)
                        return in.fail("arguments.item.component.malformed", {*name, "Not a number"}, here);
                    blank();
                } else if (!filter) return wants("=");
            }
            if (next() == ',' || (filter && next() == '|')) {
                in.skip(1);
                blank();
            } else if (next() != ']') return wants(filter ? "|" : "]");
        }
        doubt();
    }

    // Finds the fault in a data path that the reader of paths refused.
    void steps(CommandReader& in) {
        const auto next = [&] { return in.cursor() < text_.size() ? text_[in.cursor()] : '\0'; };
        bool first = true;
        while (next() && next() != ' ') {
            if (next() == '[') {
                in.skip(1);
                // The official server reads one character too far.
                if (!next()) {
                    const auto size = std::to_string(text_.size());
                    return in.fail("command.exception", {"Index " + size + " out of bounds for length " + size});
                }
                if (next() == '{') (void)literal_value(in);
                else if (next() != ']') (void)in.integer();
                if (!in.ok()) return;
                if (next() != ']') return in.fail("parsing.expected", {"]"});
                in.skip(1);
            } else if (next() == '{') (void)literal_value(in);
            else if (next() == '"' || next() == '\'') quoted(in);
            else {
                const auto start = in.cursor();
                while (next() && !std::string_view(" \"'[].{}").contains(next())) in.skip(1);
                if (start == in.cursor()) return in.fail("arguments.nbtpath.node.invalid");
            }
            if (!in.ok()) return;
            first = false;
            if (next() == '.') {
                in.skip(1);
            } else if (next() && next() != ' ' && next() != '[' && next() != '{') return in.fail("parsing.expected", {"."});
        }
        if (first) return in.fail("arguments.nbtpath.node.invalid");
        doubt();
    }

    // A number, alone or behind ~ or ^.
    void axis(CommandReader& in, bool whole) {
        const auto start = in.cursor();
        const auto text = text_.substr(start);
        const bool relative = text.starts_with('~') || text.starts_with('^');
        if (relative) in.skip(1);
        if (relative && (in.cursor() >= text_.size() || text_[in.cursor()] == ' ')) return;
        if (!text.empty() && whole && !relative) (void)in.integer();
        else if (!text.empty()) wide(in, -std::numeric_limits<double>::max(), std::numeric_limits<double>::max());
    }

    void point(CommandReader& in, int count, bool whole) {
        const auto start = in.cursor();
        const auto incomplete = count == 3 ? "argument.pos3d.incomplete" : "argument.pos2d.incomplete";
        bool local{};
        for (int i = 0; i < count; ++i) {
            if (i) {
                if (in.cursor() >= text_.size() || text_[in.cursor()] != ' ') return in.fail(incomplete, {}, start);
                in.skip(1);
            }
            const auto here = text_.substr(in.cursor());
            if (here.empty()) return in.fail(whole ? "argument.pos.missing.int" : "argument.pos.missing.double");
            const bool caret = here.starts_with('^');
            if (i == 0) local = count == 3 && caret;
            if (caret != local) return in.fail("argument.pos.mixed", {}, local ? start : in.cursor());
            axis(in, whole && !local);
            if (!in.ok()) return;
        }
    }

    [[nodiscard]] std::optional<bool> knows(std::string_view registry, const std::string& name) const {
        if (at_.packs && at_.packs->external(registry.substr(registry.find(':') + 1), name)) return true;
        if (registry == "minecraft:entity_type") return at_.tables.entity_type(name).has_value();
        if (registry == "minecraft:attribute") {
            const auto key = contracts::attribute_key(name); // also one that players do not have
            return key && contracts::attribute_exists(*key, at_.bundle.protocol);
        }
        if (registry == "minecraft:mob_effect") return gameplay::effects::id(name).has_value();
        if (registry == "minecraft:enchantment") return std::ranges::contains(server::enchantment_registry().entries, name);
        const auto* registries = server::synced_registries(at_.bundle.schema.registries);
        if (!registries || !std::ranges::contains(*registries, registry, [](const auto& r) -> std::string_view { return r.registry; })) return {};
        return server::registry_index(*registries, registry, name).has_value();
    }

    static inline const protocol::ComponentContext no_components;
    const std::vector<Node>& nodes_;
    std::string_view text_;
    const SyntaxContext& at_;
    bool modern_;
    bool unsure_{};
};
} // namespace

std::optional<CommandFailure> command_fault(const CommandHelp& help, std::string_view text, const SyntaxContext& context) {
    if (help.nodes.empty()) return {};
    return Walk(help, text, context).run();
}
} // namespace circuit::view
