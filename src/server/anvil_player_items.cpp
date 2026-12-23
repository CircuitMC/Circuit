// SPDX-License-Identifier: AGPL-3.0-only
#include "anvil_player_items.hpp"
#include "item_predicate.hpp"
#include <circuit/gameplay/items.hpp>
#include <algorithm>
#include <format>
#include <span>
#include <string_view>

namespace circuit::server::anvil::players {
namespace {
using protocol::nbt::Tag;
using Type = protocol::nbt::TagType;
using contracts::ItemStack;
using Inventory = gameplay::PlayerInventory;

// Match /data and /item. In particular the 769 saved byte -106 maps
// to the command slot 99. It is never a signed menu slot.
struct Part { std::string_view name; ItemSlot slot; };
constexpr Part parts[]{{"head", {103}}, {"feet", {100}}, {"chest", {102}},
                       {"saddle", {106, true}}, {"legs", {101}}, {"body", {105, true}}, {"offhand", {99}}};

bool valid(const ItemStack& s, const contracts::VersionBundle& bundle) {
    using gameplay::items::max_stack;
    using gameplay::items::valid_damage;
    return !s.empty() && gameplay::items::valid(s.item) && s.count <= max_stack(s) && valid_damage(s) &&
           (s.components.empty() || s.components.protocol() == bundle.protocol);
}

std::expected<void, std::string> place(ItemStack& slot, const Tag& entry, bool numbered,
                                       const contracts::VersionBundle& bundle, const Items& items) {
    if (!slot.empty()) return std::unexpected("duplicate item slot");
    if (entry.type() != Type::compound) return std::unexpected("expected item compound");
    for (const auto& k : entry.keys())
        if (k != "id" && k != "count" && k != "components" && !(numbered && k == "Slot"))
            return std::unexpected("unrecognized item field " + k);
    const auto* id = entry.find("id");
    const auto* count = entry.find("count");
    const auto* components = entry.find("components");
    if (!id || id->type() != Type::string || (count && count->type() != Type::int_) ||
        (components && components->type() != Type::compound)) return std::unexpected("invalid item fields");
    auto decoded = items.load(entry);
    if (!decoded) return std::unexpected(decoded.error());
    if (!valid(*decoded, bundle)) return std::unexpected("incompatible player stack " + id->text());
    auto restored = items.save(*decoded);
    if (!restored) return std::unexpected(restored.error());
    // Reject a codec that accepts a value it cannot subsequently restore.
    auto again = items.load(*restored);
    if (!again || *again != *decoded) return std::unexpected("irreversible item " + id->text());
    slot = std::move(*decoded);
    return {};
}

ItemStack& equipment(Inventory& inv, ItemSlot part) {
    const auto id = *part.index(0);
    if (part.extra) return inv.extra_equipment[id - contracts::extra_equipment_first];
    return inv.slots[id];
}

ItemStack* locate(Inventory& inv, bool ender, int number, bool old) {
    if (ender) return number >= 0 && number < contracts::ender_slots ? &inv.ender[number] : nullptr;
    if (number >= 0 && number < contracts::hotbar_first) return &equipment(inv, {number});
    if (old && number >= 100 && number <= 103) return &equipment(inv, {number});
    if (old && number == -106) return &equipment(inv, {99});
    return nullptr;
}

bool has_transient_items(const Inventory& p) {
    const auto held = [](const auto& slots) {
        return std::ranges::any_of(slots, [](const auto& s) { return s != ItemStack{}; });
    };
    return p.merchant.read().open() || p.cursor != ItemStack{} || held(std::span{p.slots}.first<5>()) || held(p.table) || held(p.cutter) ||
           held(p.smith) || held(p.grind) || held(p.loom) || held(p.anvil) || held(p.enchant) ||
           held(p.cartography) || held(p.beacon);
}
} // namespace

std::expected<void, std::string>
read_inventory(Inventory& p, const Tag& root, const contracts::VersionBundle& bundle, const Items& items) {
    for (bool ender : {false, true}) {
        const std::string list_name = ender ? "EnderItems" : "Inventory";
        const auto* list = root.find(list_name);
        if (!list) continue;
        if (list->type() != Type::list || list->items().size() > (ender ? contracts::ender_slots : 41) ||
            (list->element() != Type::compound && list->element() != Type::end))
            return std::unexpected("malformed " + list_name);
        for (const auto& entry : list->items()) {
            const auto* n = entry.find("Slot");
            if (!n || n->type() != Type::byte_) return std::unexpected("missing or invalid " + list_name + " Slot");
            auto* slot = locate(p, ender, static_cast<int>(n->integer()), bundle.protocol == 769);
            if (!slot) return std::unexpected(std::format("unknown {} slot {}", list_name, n->integer()));
            if (auto ok = place(*slot, entry, true, bundle, items); !ok)
                return std::unexpected(std::format("{} slot {}: {}", list_name, n->integer(), ok.error()));
        }
    }
    if (const auto* gear = root.find("equipment")) {
        if (bundle.protocol != 772 || gear->type() != Type::compound || gear->keys().size() > std::size(parts))
            return std::unexpected("unexpected equipment compound");
        for (const auto& name : gear->keys()) {
            const auto it = std::ranges::find(parts, name, &Part::name);
            if (it == std::end(parts)) return std::unexpected("unknown equipment slot " + name);
            if (auto ok = place(equipment(p, it->slot), *gear->find(name), false, bundle, items); !ok)
                return std::unexpected("equipment " + name + ": " + ok.error());
        }
    }
    return {};
}

std::expected<void, std::string>
write_inventory(const Inventory& p, Tag& root, const contracts::VersionBundle& bundle, const Items& items) {
    if (has_transient_items(p)) return std::unexpected("close the player inventory menu before export");
    if (!p.valid_extra_equipment(bundle)) return std::unexpected("unsupported body or saddle equipment");
    auto inv = Tag::list(Type::compound), ender = Tag::list(Type::compound), gear = Tag::compound();
    const auto save = [&](ItemSlot slot, std::optional<std::int8_t> index, std::string_view part = {})
            -> std::expected<void, std::string> {
        const auto& stack = *slot.read(p, 0);
        if (stack == ItemStack{}) return {};
        if (!valid(stack, bundle)) return std::unexpected(std::format("invalid stack in player slot {}", slot.number));
        auto tag = items.save(stack);
        if (!tag) return std::unexpected(tag.error());
        if (items.load(*tag) != stack) return std::unexpected("player stack changes on reloading");
        if (index) {
            tag->set("Slot", Tag::byte(*index));
            (slot.number >= 200 ? ender : inv).push(std::move(*tag));
        } else gear.set(std::string(part), std::move(*tag));
        return {};
    };
    for (int i = 0; i < contracts::hotbar_first; ++i)
        if (auto ok = save({i}, i); !ok) return ok;
    for (int i = 0; i < contracts::ender_slots; ++i)
        if (auto ok = save({200 + i}, i); !ok) return ok;
    if (bundle.protocol == 769) {
        for (int i = 100; i <= 103; ++i)
            if (auto ok = save({i}, i); !ok) return ok;
        if (auto ok = save({99}, -106); !ok) return ok;
    } else {
        for (const auto& part : parts)
            if (auto ok = save(part.slot, {}, part.name); !ok) return ok;
        if (!gear.keys().empty()) root.set("equipment", std::move(gear));
    }
    root.set("Inventory", std::move(inv));
    root.set("EnderItems", std::move(ender));
    return {};
}
} // namespace circuit::server::anvil::players
