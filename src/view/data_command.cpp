// SPDX-License-Identifier: AGPL-3.0-only
#include "data_command.hpp"
#include "../server/wire.hpp"
#include <circuit/runtime/engine.hpp>
#include <algorithm>
#include <utility>
#include "command_feedback.hpp"
#include "../server/container_command.hpp"
#include "../server/item_argument.hpp"
#include "../server/item_predicate.hpp"
#include "../server/storage_order.hpp"
#include <circuit/gameplay/items.hpp>
#include <charconv>
#include <cmath>
#include <format>

namespace circuit::view {
namespace {
using namespace command_feedback;
using namespace contracts;

Tag wrap(Tag value) {
    auto t = Tag::compound();
    t.set("", std::move(value));
    return t;
}

Tag reply(std::string key, Tag values) {
    auto t = Tag::compound();
    if (!values.items().empty()) t.set("with", std::move(values));
    t.set("translate", Tag::string(std::move(key)));
    return t;
}

Tag label(std::string_view color, std::string text) {
    auto t = Tag::compound();
    t.set("color", Tag::string(std::string(color)));
    t.set("text", Tag::string(std::move(text)));
    return t;
}

Tag parts(Tag extra, std::string prefix = {}) {
    auto t = Tag::compound();
    t.set("extra", std::move(extra));
    t.set("text", Tag::string(std::move(prefix)));
    return t;
}

struct SavedItems {
    const server::Wire& wire;
    const protocol::ContentTables& tables;
    std::size_t budget{32767};

    std::optional<Tag> entry(const ItemStack& item, std::optional<std::int8_t> slot = {}) {
        if (item.components.value_bytes() > budget) return {};
        budget -= item.components.value_bytes();
        auto patch = server::item_components(item, tables, wire.components(), wire.component_context());
        if (!patch) return {};
        const bool custom = !patch->keys().empty();
        // Both releases build the outer component map in a fresh compound.
        // A legacy copy's smaller table would put cooldown before instrument.
        if (custom) *patch = server::storage_order(*patch, false, false);
        auto t = Tag::compound();
        // A 769 slotted entry uses a different field order from the bare
        // selected item. In 772 both put the component patch first.
        const bool first = wire.protocol() == 772 || !slot;
        if (first && custom) t.set("components", std::move(*patch));
        t.set("count", Tag::int_(item.count));
        if (slot) t.set("Slot", Tag::byte(*slot));
        if (!first && custom) t.set("components", std::move(*patch));
        t.set("id", Tag::string(std::string(gameplay::items::info(item.item)->name)));
        return t;
    }

    std::optional<Tag> player(const gameplay::PlayerInventory& inv, std::uint8_t held, std::string_view field) {
        if (held >= 9) return {};
        auto root = Tag::compound();
        if (field == "SelectedItemSlot") {
            root.set("SelectedItemSlot", Tag::int_(held));
        } else if (field == "SelectedItem") {
            const auto& stack = inv.slots[hotbar_first + held];
            if (!stack.empty()) {
                auto item = entry(stack);
                if (!item) return {};
                root.set("SelectedItem", std::move(*item));
            }
        } else if (field == "Inventory" || field == "EnderItems") {
            auto list = Tag::list(TagType::compound);
            const auto append = [&](int number, std::int8_t slot) {
                const auto* stack = server::ItemSlot{number}.read(inv, held);
                if (!stack) return false;
                if (stack->empty()) return true;
                auto item = entry(*stack, slot);
                if (!item) return false;
                list.push(std::move(*item));
                return true;
            };
            if (field == "EnderItems") {
                for (int i = 0; i < ender_slots; ++i)
                    if (!append(200 + i, i)) return {};
            } else {
                for (int i = 0; i < hotbar_first; ++i)
                    if (!append(i, i)) return {};
                if (wire.protocol() == 769) {
                    for (int i = 100; i <= 103; ++i)
                        if (!append(i, i)) return {};
                    if (!append(99, -106)) return {};
                }
            }
            root.set(std::string(field), std::move(list));
        } else if (field == "equipment") {
            // The new save shape omits an empty equipment compound. A
            // single missing slot inside a nonempty compound has a
            // different failing path. Use the observed field order.
            if (wire.protocol() == 772) {
                struct Part { std::string_view name; int number; };
                constexpr Part parts[] = {{"head", 103}, {"feet", 100}, {"chest", 102},
                                          {"legs", 101}, {"offhand", 99}};
                auto equipment = Tag::compound();
                for (const auto& part : parts) {
                    const auto* stack = server::ItemSlot{part.number}.read(inv, held);
                    if (!stack) return {};
                    if (stack->empty()) continue;
                    auto item = entry(*stack);
                    if (!item) return {};
                    equipment.set(std::string(part.name), std::move(*item));
                }
                if (!equipment.keys().empty()) root.set("equipment", std::move(equipment));
            }
        } else return {};
        return root;
    }
};

Tag coordinates(BlockPos p) {
    return Tag::int_array({p.x, p.y, p.z});
}

Tag spawn_data(const gameplay::PlayerAvatar& avatar, bool modern) {
    auto root = Tag::compound();
    if (!avatar.respawn) return root;
    const auto& point = *avatar.respawn;
    const auto world = std::string(dimension_name(point.dimension));
    if (modern) {
        // The compact record omits defaults, even for a forced point.
        auto saved = Tag::compound();
        saved.set("pos", coordinates(point.position));
        if (point.forced) saved.set("forced", Tag::boolean(true));
        if (point.angle != 0) saved.set("angle", Tag::float_(point.angle));
        if (point.dimension != DimensionId::overworld) saved.set("dimension", Tag::string(world));
        root.set("respawn", std::move(saved));
    } else {
        root.set("SpawnX", Tag::int_(point.position.x));
        root.set("SpawnY", Tag::int_(point.position.y));
        root.set("SpawnZ", Tag::int_(point.position.z));
        root.set("SpawnAngle", Tag::float_(point.angle));
        root.set("SpawnForced", Tag::boolean(point.forced));
        root.set("SpawnDimension", Tag::string(world));
    }
    return root;
}

// Project only the requested root from the last published avatar. A whole
// player save contains additional state that is not available to this view.
std::optional<Tag> player_field(const gameplay::PlayerInventory& player, std::string_view key, bool modern) {
    if (!player.avatar) return {};
    const auto& avatar = *player.avatar;
    const auto& living = avatar.living;
    Tag value;
    if (key == "XpLevel") value = Tag::int_(player.xp_level);
    else if (key == "XpTotal") value = Tag::int_(player.xp_total);
    else if (key == "XpP") value = Tag::float_(player.xp_progress);
    else if (key == "Health") value = Tag::float_(living.health);
    else if (key == "AbsorptionAmount") value = Tag::float_(living.absorption);
    else if (key == "Air" || key == "Fire") {
        const auto ticks = key == "Air" ? living.air : living.fire_ticks;
        if (!std::in_range<std::int16_t>(ticks)) return {};
        value = Tag::short_(static_cast<std::int16_t>(ticks));
    } else if (key == "foodLevel") value = Tag::int_(avatar.food);
    else if (key == "foodSaturationLevel") value = Tag::float_(avatar.saturation);
    else if (key == "foodExhaustionLevel") value = Tag::float_(avatar.exhaustion);
    else if (key == "foodTickTimer") value = Tag::int_(avatar.food_timer);
    else if (key == "SleepTimer") value = Tag::short_(avatar.sleep_timer);
    else if (key == "playerGameType") value = Tag::int_(avatar.game_mode);
    else if (key == "Dimension") value = Tag::string(std::string(dimension_name(avatar.dimension)));
    else if (key == "OnGround") value = Tag::byte(avatar.on_ground);
    else if (key == "PortalCooldown") value = Tag::int_(avatar.portal.cooldown);
    else if (key == "seenCredits") value = Tag::byte(avatar.seen_credits);
    else if (key == "respawn" || key == "SpawnX" || key == "SpawnY" || key == "SpawnZ" ||
             key == "SpawnAngle" || key == "SpawnForced" || key == "SpawnDimension")
        return spawn_data(avatar, modern);
    else if (key == "LastDeathLocation") {
        if (!avatar.last_death) return Tag::compound();
        value = Tag::compound();
        value.set("pos", coordinates(avatar.last_death->position));
        value.set("dimension", Tag::string(std::string(dimension_name(avatar.last_death->dimension))));
    } else if (key == "FallDistance" || key == "fall_distance") {
        if (modern != (key == "fall_distance")) return Tag::compound();
        value = modern ? Tag::double_(avatar.fall_distance) : Tag::float_(static_cast<float>(avatar.fall_distance));
    } else if (key == "Pos") {
        value = Tag::list(TagType::double_);
        for (auto n : {avatar.position.x, avatar.position.y, avatar.position.z}) value.push(Tag::double_(n));
    } else if (key == "Rotation") {
        value = Tag::list(TagType::float_);
        value.push(Tag::float_(avatar.yaw));
        value.push(Tag::float_(avatar.pitch));
    } else return {};
    auto root = Tag::compound();
    root.set(std::string(key), std::move(value));
    return root;
}

// Project the saved list, not the combined chest menu. Empty slots are
// absent and the Slot field still identifies the physical position.
std::optional<Tag> inventory(const gameplay::BlockEntity& box, BlockPos pos, const server::Wire& wire,
                             const protocol::ContentTables& tables) {
    const bool chest = box.kind == gameplay::BlockType::chest;
    const bool modern = wire.protocol() == 772;
    if ((!chest && box.kind != gameplay::BlockType::barrel) || !box.saved.empty() ||
        !box.components.empty() || box.slots.size() != gameplay::container_size(box.kind)) return {};
    auto list = Tag::list(TagType::compound);
    SavedItems saved{wire, tables};
    for (std::size_t i = 0; i < box.slots.size(); ++i) {
        if (box.slots[i].empty()) continue;
        auto item = saved.entry(box.slots[i], static_cast<std::int8_t>(i));
        if (!item) return {};
        list.push(std::move(*item));
    }
    auto root = Tag::compound();
    if (modern) root.set("components", Tag::compound());
    root.set("x", Tag::int_(pos.x));
    root.set("y", Tag::int_(pos.y));
    root.set("Items", std::move(list));
    root.set("z", Tag::int_(pos.z));
    root.set("id", Tag::string(chest ? "minecraft:chest" : "minecraft:barrel"));
    return root;
}

bool simple(std::string_view name) {
    return !name.empty() && name.find_first_not_of("0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz_-+")
                               == std::string_view::npos;
}

// Match a field path and list or position selectors. Missing
// fields prune that branch before checking whether the result is unique.
struct Selection {
    std::vector<const Tag*> matches;
    std::vector<Tag> position;
    std::string_view missing{};
    bool select(const Tag& root, std::string_view path, bool player, bool stacks, bool modern) {
        matches.push_back(&root);
        const auto original = path;
        const auto checkpoint = [&] {
            if (matches.empty() && missing.empty())
                missing = original.substr(0, original.size() - path.size());
        };
        for (unsigned depth = 0; !path.empty(); ++depth) {
            if (depth >= (stacks ? 72u : 8u)) return false;
            std::string_view key;
            if (path.front() == '"') {
                const auto end = path.find('"', 1);
                if (end == path.npos || end == 1) return false;
                key = path.substr(1, end - 1);
                if (key.contains('\\')) return false;
                path.remove_prefix(end + 1);
            } else {
                key = path.substr(0, path.find_first_of(".["));
                if (!simple(key)) return false;
                path.remove_prefix(key.size());
            }
            for (auto& value : matches) value = value->type() == TagType::compound ? value->find(key) : nullptr;
            std::erase(matches, nullptr);
            checkpoint();
            if (path.starts_with('[')) {
                const bool slots = !depth && (player ? key == "Inventory" || key == "EnderItems" : key == "Items");
                const bool vector = player && (key == "Pos" || key == "Rotation");
                const bool location = player && depth == 1 && key == "pos" &&
                    (original.starts_with("respawn.") || original.starts_with("LastDeathLocation."));
                const bool child = stacks && depth && matches.size() == 1 && matches.front()->type() == TagType::list;
                if (!location && !child && (depth || (!slots && !vector) || matches.size() != 1)) return false;
                const auto end = path.find(']');
                if (end == path.npos) return false;
                auto index = path.substr(1, end - 1);
                // Keep the extracted integer tags alive through formatting.
                // A missing parent keeps its own shorter error path.
                if (location && !matches.empty()) {
                    if (matches.size() != 1 || matches.front()->type() != TagType::int_array) return false;
                    for (auto n : matches.front()->array()) position.push_back(Tag::int_(static_cast<std::int32_t>(n)));
                }
                const auto& list = location ? position : matches.front()->items();
                matches.clear();
                const auto element = [&](const Tag& item) {
                    return modern && child ? &server::storage_element(item) : &item;
                };
                if (index.empty()) {
                    for (const Tag& item : list) matches.push_back(element(item));
                } else {
                    const bool byte_slot = index.ends_with("b}");
                    const bool slot = index.starts_with("{Slot:") && (byte_slot || (player && index.ends_with('}')));
                    if (slot) {
                        index.remove_prefix(6);
                        index.remove_suffix(byte_slot ? 2 : 1);
                    }
                    int n{};
                    const auto [last, ec] = std::from_chars(index.data(), index.data() + index.size(), n);
                    if (ec != std::errc{} || last != index.data() + index.size()) return false;
                    if (slot) {
                        // An untyped integer does not match an NBT byte.
                        if (byte_slot && (n < -128 || n > 127)) return false;
                        for (const Tag& item : list)
                            if (slots && byte_slot && item.find("Slot")->integer() == n) matches.push_back(&item);
                    } else {
                        if (n < 0) n += static_cast<int>(list.size());
                        if (n >= 0 && std::cmp_less(n, list.size())) matches.push_back(element(list[n]));
                    }
                }
                path.remove_prefix(end + 1);
                checkpoint();
            }
            if (path.empty()) break;
            if (!path.starts_with('.') || path.size() == 1) return false;
            path.remove_prefix(1);
        }
        return true;
    }
};

// Bound both the returned text and its structured decoration. A value
// outside this SNBT subset is refused rather than silently shortened.
struct Display {
    bool avatar{};
    bool storage{};
    bool stacks{};
    bool modern{};
    Tag extra = Tag::list(TagType::compound);
    std::size_t budget = 16384;
    void literal(std::string text) { extra.push(wrap(Tag::string(std::move(text)))); }
    bool text(std::string_view s) {
        if (s.size() > budget || s.find_first_of("\\\"'") != s.npos ||
            std::ranges::any_of(s, [](unsigned char c) { return c < 32 || c == 127; })) return false;
        budget -= s.size();
        return true;
    }
    // Render the shortest round-trip value in its original precision.
    // The SNBT exponent threshold and spelling differ from general format.
    template<class T>
    bool floating(T value, const char* suffix) {
        if (!std::isfinite(value)) return false;
        const auto magnitude = std::abs(value);
        const bool scientific = magnitude != 0 && (magnitude < T(0.001) || magnitude >= T(1e7));
        char buffer[64];
        const auto format = scientific ? std::chars_format::scientific : std::chars_format::fixed;
        const auto [end, ec] = std::to_chars(buffer, buffer + sizeof(buffer), value, format);
        if (ec != std::errc{}) return false;
        const auto split = std::find(buffer, end, 'e');
        std::string text(buffer, split);
        if (!text.contains('.')) text += ".0";
        if (split != end) {
            auto first = split + 1;
            if (first != end && *first == '+') ++first;
            int exponent{};
            const auto [next, error] = std::from_chars(first, end, exponent);
            if (error != std::errc{} || next != end) return false;
            text += "E" + std::to_string(exponent);
        }
        extra.push(label("gold", std::move(text)));
        extra.push(label("red", suffix));
        return true;
    }
    bool append(const Tag& t, unsigned depth = 0) {
        // An indexed child adds a list, a row, an item and a component
        // compound. Allow all 16 layers plus the surrounding inventory.
        if (depth > (stacks ? 72u : 8u) || extra.items().size() >= 2048) return false;
        switch (t.type()) {
        case TagType::int_:
        case TagType::byte_:
        case TagType::short_:
        case TagType::long_:
            extra.push(label("gold", std::to_string(t.integer())));
            if (t.type() != TagType::int_)
                extra.push(label("red", t.type() == TagType::byte_ ? "b" : t.type() == TagType::short_ ? "s" : "L"));
            return true;
        case TagType::float_:
            return (stacks || avatar) && floating(static_cast<float>(t.real()), "f");
        case TagType::double_:
            return (stacks || avatar) && floating(t.real(), "d");
        case TagType::byte_array:
        case TagType::long_array:
        case TagType::int_array: {
            const auto type = t.type();
            if (!stacks && !storage && (!avatar || type != TagType::int_array || t.array().size() != 3)) return false;
            if (t.array().size() > 512) return false;
            literal("[");
            const auto kind = type == TagType::int_array ? "I" : type == TagType::byte_array ? "B" : "L";
            extra.push(label("red", kind));
            literal(";");
            for (std::size_t i = 0; i < t.array().size(); ++i) {
                if (i) literal(",");
                literal(" ");
                extra.push(label("gold", std::to_string(t.array()[i])));
                if (type != TagType::int_array) extra.push(label("red", kind));
            }
            literal("]");
            return true;
        }
        case TagType::string:
            if (stacks) {
                const auto& value = t.text();
                if (value.size() > budget) return false;
                const auto quote = value.find_first_of("'\"");
                const char delimiter = quote != value.npos && value[quote] == '"' ? '\'' : '"';
                std::string escaped;
                for (const unsigned char c : value) {
                    if (c < 32 || c == 127) return false;
                    if (c == delimiter || c == '\\') escaped.push_back('\\');
                    escaped.push_back(static_cast<char>(c));
                }
                if (escaped.size() > budget) return false;
                budget -= escaped.size();
                literal(std::string(1, delimiter));
                extra.push(label("green", std::move(escaped)));
                literal(std::string(1, delimiter));
                return true;
            }
            if (!text(t.text())) return false;
            literal("\"");
            extra.push(label("green", t.text()));
            literal("\"");
            return true;
        case TagType::compound:
        case TagType::list:
            break;
        default: return false;
        }
        const bool list = t.type() == TagType::list;
        if (t.items().empty()) {
            literal(list ? "[]" : "{}");
            return true;
        }
        literal(list ? "[" : "{");
        for (std::size_t i = 0; i < t.items().size(); ++i) {
            if (i) literal(", ");
            if (!list) {
                const auto& key = t.keys()[i];
                if (!text(key)) return false;
                auto name = label("aqua", key);
                if (!simple(key)) {
                    auto quoted = Tag::list(TagType::compound);
                    quoted.push(std::move(name));
                    quoted.push(wrap(Tag::string("\"")));
                    name = parts(std::move(quoted), "\"");
                }
                extra.push(std::move(name));
                literal(": ");
            }
            const auto& item = t.items()[i];
            const bool mixed = list && (storage || (stacks && modern));
            if (!append(mixed ? server::storage_element(item) : item, depth + 1)) return false;
        }
        literal(list ? "]" : "}");
        return true;
    }

    std::optional<Tag> render(const Tag& t) {
        if ((t.type() == TagType::list || t.type() == TagType::compound) && t.items().empty())
            return parts(strings({t.type() == TagType::list ? "[]" : "{}"}));
        if (!append(t) || extra.items().size() > 2048) return {};
        return parts(std::move(extra));
    }
};

Tag error(std::string key, Tag values = {}) {
    auto extra = Tag::list(TagType::compound);
    extra.push(reply(std::move(key), std::move(values)));
    auto line = Tag::compound();
    line.set("color", Tag::string("red"));
    line.set("extra", std::move(extra));
    line.set("text", Tag::string(""));
    return line;
}

Tag unsupported(bool player) {
    return protocol::nbt::colored_text(player ? "Unsupported player data query." : "Unsupported block data query.", "red");
}

enum class Record { block, inventory, avatar, storage };

Tag describe(const Tag& value, std::string_view path, std::optional<std::string_view> multiplier,
             Tag subject, Record record, bool modern = false) {
    const bool storage = record == Record::storage;
    const bool player = record != Record::block;
    const auto unavailable = [&] {
        return storage ? protocol::nbt::colored_text("Unsupported storage query.", "red") : unsupported(player);
    };
    auto values = Tag::list(TagType::compound);
    if (multiplier) values.push(wrap(Tag::string(std::string(path))));
    if (player) values.push(std::move(subject));
    else for (const auto& n : subject.items()) values.push(n);
    if (multiplier) {
        const auto number = *multiplier;
        double scale{};
        const auto [last, ec] = std::from_chars(number.data(), number.data() + number.size(), scale, std::chars_format::fixed);
        if (ec != std::errc{} || last != number.data() + number.size() || !std::isfinite(scale))
            return unavailable();
        const bool real = value.type() == TagType::float_ || value.type() == TagType::double_;
        if (!real && (value.type() < TagType::byte_ || value.type() > (storage ? TagType::long_ : TagType::int_))) {
            if (player && value.type() != TagType::long_) return error("commands.data.get.invalid", strings({path}));
            return unavailable();
        }
        const auto result = std::floor(scale * (real ? value.real() : value.integer()));
        if (!std::isfinite(result) || result < INT32_MIN || result > INT32_MAX || std::abs(scale) > INT32_MAX)
            return unavailable();
        values.push(wrap(Tag::string(std::format("{:.2f}", scale))));
        values.push(wrap(Tag::int_(static_cast<std::int32_t>(result))));
        if (storage) return reply("commands.data.storage.get", std::move(values));
        return reply(player ? "commands.data.entity.get" : "commands.data.block.get", std::move(values));
    }
    auto rendered = Display{.avatar = storage || record == Record::avatar, .storage = storage,
                            .stacks = record == Record::inventory || record == Record::block, .modern = modern}.render(value);
    if (!rendered) return unavailable();
    values.push(std::move(*rendered));
    if (storage) return reply("commands.data.storage.query", std::move(values));
    return reply(player ? "commands.data.entity.query" : "commands.data.block.query", std::move(values));
}

Tag query(const Tag& root, std::string_view path, std::optional<std::string_view> multiplier,
          Tag subject, Record record, bool modern) {
    const bool player = record != Record::block;
    Selection selected;
    if (!selected.select(root, path, player, record == Record::inventory || record == Record::block, modern))
        return unsupported(player);
    if (!selected.missing.empty()) return error("arguments.nbtpath.nothing_found", strings({selected.missing}));
    if (selected.matches.size() != 1) return error("commands.data.get.multiple");
    return describe(*selected.matches.front(), path, multiplier, std::move(subject), record, modern);
}
} // namespace

Tag storage_data_query(const Tag& value, std::string_view id, std::string_view path,
                       std::optional<std::string_view> multiplier) {
    return describe(value, path, multiplier, wrap(Tag::string(std::string(id))), Record::storage);
}

std::optional<std::string> storage_text(const Tag& tag) {
    // Diagnostics use compact, key-sorted SNBT. Numeric sources retain
    // their type suffix even when converted to an ordinary string.
    Display text{.avatar = true};
    if (!text.append(protocol::nbt::canonical(tag))) return {};
    std::string result;
    for (const auto& part : text.extra.items()) {
        if (const auto* literal = part.find("")) {
            auto token = std::string_view(literal->text());
            if (token.ends_with(' ')) token.remove_suffix(1);
            result += token;
        } else if (const auto* field = part.find("text"); field && !part.find("extra")) result += field->text();
        else return {};
    }
    return result;
}

std::optional<Tag> player_data_source(const gameplay::PlayerInventory& player, std::uint8_t held, bool settled,
    std::string_view key, const protocol::ContentTables& tables, const server::Wire& wire) {
    auto root = SavedItems{wire, tables}.player(player, held, key);
    if (!root && settled) root = player_field(player, key, wire.protocol() == 772);
    return root;
}

std::optional<Tag> block_data_source(const gameplay::BlockEntity& box, contracts::BlockPos pos,
    const protocol::ContentTables& tables, const server::Wire& wire) {
    return inventory(box, pos, wire, tables);
}

protocol::nbt::Tag player_data_query(std::span<const std::string_view> args, const gameplay::PlayerInventory& player,
    std::uint8_t held, bool settled, Tag name, const protocol::ContentTables& tables, const server::Wire& wire) {
    if (args.empty() || args.size() > 2 || args[0].empty()) return unsupported(true);
    const auto path = args[0];
    const auto key = path.substr(0, path.find_first_of(".["));
    auto root = SavedItems{wire, tables}.player(player, held, key);
    const auto record = root ? Record::inventory : Record::avatar;
    if (!root && settled) root = player_field(player, key, wire.protocol() == 772);
    if (!root) return unsupported(true);
    return query(*root, path, args.size() == 2 ? std::optional{args[1]} : std::nullopt, std::move(name), record, wire.protocol() == 772);
}

protocol::nbt::Tag block_data_query(std::span<const std::string_view> args, const server::CommandSource& source,
    const CommandQueue& queue, const protocol::ContentTables& tables, const server::Wire& wire) {
    if (args.size() < 6 || args.size() > 8 || args[1] != "get" || args[2] != "block") return unsupported(false);
    const auto& engine = source.engine;
    const auto pos = server::container_position(args.subspan(3, 3), source, queue);
    if (!pos) return unsupported(false);
    const auto state = engine.block(source.level, *pos);
    if (!state && state.error() == ErrorCode::unloaded_chunk) return error("argument.pos.unloaded");
    if (!state) return unsupported(false);
    const auto box = engine.block_entity(source.level, *pos);
    if (!box) return unsupported(false);
    if (!*box) return error("commands.data.block.invalid");
    if ((*box)->kind != state->type()) return unsupported(false);
    const auto root = inventory(**box, *pos, wire, tables);
    if (!root) return unsupported(false);
    const auto path = args.size() > 6 ? args[6] : std::string_view{};
    auto fields = Tag::list(TagType::compound);
    for (auto n : {pos->x, pos->y, pos->z}) fields.push(wrap(Tag::int_(n)));
    return query(*root, path, args.size() == 8 ? std::optional{args[7]} : std::nullopt, std::move(fields), Record::block, wire.protocol() == 772);
}

} // namespace circuit::view
