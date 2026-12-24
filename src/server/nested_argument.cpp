// SPDX-License-Identifier: AGPL-3.0-only
#include "nested_argument.hpp"
#include "instrument_argument.hpp"
#include "item_predicate.hpp"
#include "item_metadata.hpp"
#include "item_text.hpp"
#include "potion_components.hpp"
#include "stew_components.hpp"
#include "block_predicate_components.hpp"
#include "storage_order.hpp"
#include <circuit/gameplay/items.hpp>
#include <algorithm>
#include <array>
#include <cmath>
#include <utility>

namespace circuit::server::nested_argument {
using namespace protocol;
using nbt::Tag;
using nbt::TagType;
using contracts::ItemStack;
using contracts::ComponentPatch;
namespace items = gameplay::items;
namespace nested = anvil::nested;

namespace {
std::uint16_t remainder(std::uint16_t item) {
    switch (item) {
    case items::honey_bottle: case items::potion: return items::glass_bottle;
    case items::milk_bucket: return items::bucket;
    case items::mushroom_stew: case items::rabbit_stew: case items::suspicious_stew: case items::beetroot_soup:
        return items::bowl;
    default: return 0;
    }
}

std::optional<std::int32_t> number(const Tag* value) {
    if (!value) return {};
    switch (value->type()) {
    case TagType::byte_: case TagType::short_: case TagType::int_: case TagType::long_:
        if (!std::in_range<std::int32_t>(value->integer())) return {};
        return static_cast<std::int32_t>(value->integer());
    case TagType::float_: case TagType::double_:
        if (!std::isfinite(value->real()) || value->real() < INT32_MIN || value->real() > INT32_MAX) return {};
        return static_cast<std::int32_t>(value->real());
    default: return {};
    }
}

// The command codec defaults an absent or invalid count to one. For
// indexed stacks it checks the item's own maximum after applying the patch.
std::optional<Tag> stack_fields(const Tag& raw) {
    const auto* id = raw.find("id");
    if (!id || id->type() != TagType::string) return {};
    const auto count = number(raw.find("count")).value_or(1);
    auto item = Tag::compound();
    item.set("id", *id);
    item.set("count", Tag::int_(count >= 1 && count <= contracts::max_stack_size ? count : 1));
    if (const auto* components = raw.find("components")) item.set("components", *components);
    return item;
}

bool mirror(std::string_view key) {
    return key == "custom_data" || key == "intangible_projectile" || item_metadata::accepts(key) || key == "trim" ||
           key == "tooltip_display" || key == "hide_additional_tooltip" || key == "hide_tooltip" ||
           key == "banner_patterns" || key == "base_color" || instrument_argument::accepts(key);
}
} // namespace

bool has_default(std::uint16_t item, std::string_view key) {
    if (key == "charged_projectiles") return item == items::crossbow;
    if (key == "suspicious_stew_effects") return item == items::suspicious_stew;
    if (key == "potion_contents") return item == items::potion || item == items::splash_potion ||
                                         item == items::lingering_potion || item == items::tipped_arrow;
    if (key == "use_remainder") return remainder(item) != 0;
    const auto* info = items::info(item);
    if (!info) return false;
    if (key == "bundle_contents") return info->name == "minecraft:bundle" || info->name.ends_with("_bundle");
    if (key != "container") return false;
    if (info->name.ends_with("_shulker_box")) return true;
    switch (item) {
    case items::barrel: case items::chest: case items::trapped_chest: case items::shulker_box:
    case items::dropper: case items::dispenser: case items::hopper: case items::furnace:
    case items::blast_furnace: case items::smoker: case items::brewing_stand: case items::crafter:
    case items::decorated_pot: case items::chiseled_bookshelf: case items::campfire: case items::soul_campfire:
        return true;
    default: return false;
    }
}

bool matches_default(std::uint16_t item, std::string_view key, std::span<const std::byte> value, std::int32_t version) {
    if (!has_default(item, key)) return false;
    if (key == "potion_contents")
        return value.size() == 4 && std::ranges::all_of(value, [](auto byte) { return byte == std::byte{}; });
    if (key != "use_remainder") return value.size() == 1 && value.front() == std::byte{};
    const auto* tables = ContentTables::for_protocol(version);
    const auto* info = items::info(remainder(item));
    if (!tables || !info) return false;
    const auto id = tables->item_id(info->name);
    Reader reader(value);
    return id && reader.varint() == 1 && reader.varint() == *id && reader.varint() == 0 && reader.varint() == 0 &&
           !reader.remaining();
}

std::optional<ItemStack> Components::stack(const Tag& raw) {
    if (inspect_existing || filter || tables.protocol() != codec.protocol() || raw.type() != TagType::compound) return {};
    for (const auto& key : raw.keys())
        if (key != "id" && key != "count" && key != "components") return {};
    if (const auto* count = raw.find("count")) {
        if (count->type() != TagType::byte_ && count->type() != TagType::short_ &&
            count->type() != TagType::int_ && count->type() != TagType::long_) return {};
        if (count->integer() < 1 || count->integer() > contracts::max_stack_size) return {};
    }
    const auto fields = stack_fields(raw);
    if (!fields) return {};
    // Charge the whole encoded stack once. A rejected equipment slot
    // leaves the shared command budget available to the caller.
    auto next = budget;
    std::optional<ItemStack> result;
    const nested::Stacks stacks{tables, codec, context};
    const auto wire = stacks.read(Layout::single, *fields, {&next},
        [&](const Tag& item, Cursor cursor) -> std::expected<ItemStack, std::string> {
            cursor.loose_count = false;
            result = child(item, cursor);
            if (!result) return std::unexpected("invalid equipment stack");
            return *result;
        });
    if (!wire || wire->size() > 32767) return {};
    budget = next;
    return result;
}

std::optional<Bytes> Components::encode(Layout form, const Tag& raw) {
    return read(form, raw, {&budget});
}

std::optional<Bytes> Components::read(Layout form, const Tag& raw, Cursor cursor) {
    Tag value;
    if (form == Layout::single) {
        auto stack = stack_fields(raw);
        if (!stack) return {};
        value = std::move(*stack);
    } else {
        if (raw.type() != TagType::list || raw.items().size() > nested::list_limit(form) ||
            (raw.element() != TagType::compound && raw.element() != TagType::end)) return {};
        value = Tag::list(TagType::end);
        std::array<const Tag*, 256> indexed{};
        for (const auto& row : raw.items()) {
            if (form != Layout::indexed) {
                auto stack = stack_fields(row);
                if (!stack) return {};
                value.push(std::move(*stack));
                continue;
            }
            const auto slot = number(row.find("slot"));
            const auto* item = row.find("item");
            if (!slot || !std::in_range<std::uint8_t>(*slot) || !item) return {};
            auto& previous = indexed[static_cast<std::size_t>(*slot)];
            if (previous) {
                // Each occurrence must be valid even when a later one wins.
                if (!cursor.budget->slots || cursor.depth >= 16) return {};
                --cursor.budget->slots;
                auto old = stack_fields(*previous);
                if (!old || !child(*old, {cursor.budget, cursor.depth + 1})) return {};
            }
            previous = item;
        }
        if (form == Layout::indexed) {
            for (std::size_t i = 0; i < indexed.size(); ++i) {
                if (!indexed[i]) continue;
                auto entry = Tag::compound();
                entry.set("slot", Tag::int_(static_cast<std::int32_t>(i)));
                auto stack = stack_fields(*indexed[i]);
                if (!stack) return {};
                entry.set("item", std::move(*stack));
                value.push(std::move(entry));
            }
        }
    }
    const nested::Stacks stacks{tables, codec, context};
    auto result = stacks.read(form, value, cursor, [this](const Tag& tag, Cursor next) -> std::expected<ItemStack, std::string> {
        if (auto item = child(tag, next)) return std::move(*item);
        return std::unexpected("invalid nested item argument");
    });
    if (!result || result->size() > 32767) return {};
    return std::move(*result);
}

std::optional<ItemStack> Components::child(const Tag& tag, Cursor cursor) {
    const auto& id = tag.find("id")->text();
    const auto name = id.contains(':') ? id : "minecraft:" + id;
    const auto item = items::by_name(name);
    const auto wire = tables.item_id(name);
    if (!item || !wire || *wire <= 0) return {};
    ItemStack stack{*item, static_cast<std::uint8_t>(tag.find("count")->integer())};
    if (const auto* fields = tag.find("components")) {
        if (fields->type() != TagType::compound || fields->keys().size() > 6) return {};
        std::vector<std::uint16_t> seen, removed;
        std::vector<ComponentPatch::Added> added;
        std::optional<std::int32_t> damage;
        for (std::size_t i = 0; i < fields->keys().size(); ++i) {
            auto key = std::string_view(fields->keys()[i]);
            const auto& value = fields->items()[i];
            const bool remove = key.starts_with('!');
            if (remove) key.remove_prefix(1);
            if (key.starts_with("minecraft:")) key.remove_prefix(10);
            const auto type = codec.type_id(key);
            if (!type || std::ranges::find(seen, *type) != seen.end()) return {};
            seen.push_back(*type);
            if (remove) {
                if ((!nested::layout(key) && !instrument_argument::accepts(key) && !block_predicate_key(key) &&
                     !item_metadata::accepts(key) && key != "damage" && key != "potion_contents" &&
                     key != "suspicious_stew_effects" && key != "intangible_projectile") || value != Tag::compound()) return {};
                if ((key == "damage" && items::info(*item)->max_damage) ||
                    has_default(*item, key) || instrument_argument::has_default(*item, key, codec.protocol()) ||
                    (item_metadata::accepts(key) && item_metadata::has_default(*item, key, codec.protocol())))
                    removed.push_back(*type);
            } else if (key == "damage") {
                damage = number(&value);
                if (!damage || *damage < 0) return {};
            } else {
                auto bytes = key == "potion_contents" ? potion_from_tag(value, potion_form(*item, false))
                                                       : component(*type, value, cursor);
                if (!bytes) return {};
                if (matches_default(*item, key, *bytes, codec.protocol()) ||
                    (key == "use_cooldown" && instrument_argument::matches_cooldown(*item, *bytes))) continue;
                if (item_metadata::accepts(key) && item_metadata::default_value(*item, key, codec.protocol()) == bytes) continue;
                added.push_back({*type, std::move(*bytes)});
            }
        }
        Writer writer;
        writer.varint(static_cast<std::int32_t>(added.size())).varint(static_cast<std::int32_t>(removed.size()));
        for (const auto& part : added) writer.varint(part.type).raw(part.value);
        for (const auto type : removed) writer.varint(type);
        Reader reader(writer.bytes());
        auto patch = codec.read(reader, context);
        if (!patch || patch->damage || reader.remaining()) return {};
        stack.components = std::move(patch->rest);
        if (!items::assign_damage(stack, codec.protocol(), damage) ||
            (!inspect_existing && items::max_stack(stack) > 1 && items::max_damage(stack) > 0)) return {};
    }
    if (!cursor.loose_count && stack.count > items::max_stack(stack)) return {};
    return stack;
}

std::optional<Bytes> Components::component(std::uint16_t type, const Tag& value, Cursor cursor) {
    const auto key = codec.type_name(type);
    if (const auto form = nested::layout(key)) return read(*form, value, cursor);
    if (block_predicate_key(key))
        return block_predicate_from_tag(codec, type, value, context, PredicateForm::command, filter);
    if (key == "suspicious_stew_effects") return stew_from_tag(value, StewForm::command);
    if (key == "intangible_projectile") {
        if (value.type() != TagType::compound) return {};
        if (auto bytes = codec.from_save(type, Tag::compound(), context)) return std::move(*bytes);
        return {};
    }
    if (enchanted && key == "enchantments") {
        if (auto bytes = codec.from_save(type, value, context)) return std::move(*bytes);
        return {};
    }
    if (!mirror(key) || (key == "custom_data" && value.type() != TagType::compound)) return {};
    if (item_metadata::accepts(key)) return item_metadata::encode(codec, type, value, context);
    auto tracked = context;
    if (filter && context.id_of && (key == "trim" || key == "banner_patterns" || key == "instrument")) {
        tracked.id_of = [this](std::string_view registry, std::string_view name) -> std::optional<std::uint32_t> {
            const auto id = context.id_of(registry, name);
            if (!id) return {};
            for (auto kind : {"banner_pattern", "trim_material", "trim_pattern", "instrument"}) {
                if (registry != kind) continue;
                filter->registry.push_back({kind, std::string(name), *id});
                return id;
            }
            return {};
        };
    }
    if (instrument_argument::accepts(key)) {
        const auto normalized = instrument_argument::normalize(key, value);
        if (!normalized) return {};
        if (auto bytes = codec.from_save(type, *normalized, tracked)) return std::move(*bytes);
        return {};
    }
    if (auto bytes = codec.from_save(type, value, tracked)) return std::move(*bytes);
    return {};
}

std::optional<Tag> Components::describe(Layout form, const Bytes& bytes) {
    auto tag = write(form, bytes, {&budget});
    if (!tag) return {};
    // Copying an item must not silently rewrite an unfamiliar nested component.
    Components check{tables, codec, context};
    check.inspect_existing = inspect_existing;
    if (check.encode(form, *tag) != bytes) return {};
    return storage_order(*tag, codec.protocol() == 769);
}

std::optional<Tag> Components::write(Layout form, const Bytes& bytes, Cursor cursor) {
    const nested::Stacks stacks{tables, codec, context};
    auto result = stacks.write(form, bytes, cursor,
        [this](Tag& tag, const ItemStack& stack, Cursor next) -> std::expected<void, std::string> {
            auto parts = fields(stack, next);
            if (!parts) return std::unexpected("unsupported nested component");
            if (!parts->keys().empty()) tag.set("components", std::move(*parts));
            return {};
        });
    if (!result) return {};
    return std::move(*result);
}

std::optional<Tag> Components::fields(const ItemStack& stack, Cursor cursor) {
    auto result = Tag::compound();
    const auto parts = items::split_damage(stack);
    if (!parts) return {};
    if (parts->damage) result.set("minecraft:damage", Tag::int_(*parts->damage));
    for (const auto& part : parts->rest.added()) {
        const auto key = codec.type_name(part.type);
        std::optional<Tag> value;
        if (const auto form = nested::layout(key)) value = write(*form, part.value, cursor);
        else if (block_predicate_key(key)) value = block_predicate_to_tag(codec, part.type, part.value, context);
        else if (key == "potion_contents") value = potion_to_tag(codec, stack.components, part, potion_form(stack.item, true));
        else if (key == "suspicious_stew_effects") value = stew_to_tag(codec, stack.components, part);
        else if (mirror(key)) {
            if (auto saved = codec.to_save(part.type, part.value, context))
                value = codec.protocol() == 772 && item_metadata::text(key) ? item_metadata::text_fields(*saved) :
                    (key == "custom_data" || item_metadata::entity_data(key) || key == "block_state" ||
                     key == "bees" || key == "food" || item_metadata::has_actions(key) || item_metadata::firework(key))
                        ? storage_order(*saved, false) : std::move(*saved);
        }
        if (!value) return {};
        result.set("minecraft:" + std::string(key), std::move(*value));
    }
    for (const auto type : stack.components.removed()) {
        const auto key = codec.type_name(type);
        if (!has_default(stack.item, key) && !instrument_argument::has_default(stack.item, key, codec.protocol()) &&
            !block_predicate_key(key) && !item_metadata::accepts(key) && key != "damage") return {};
        result.set("!minecraft:" + std::string(key), Tag::compound());
    }
    return result;
}
} // namespace circuit::server::nested_argument
