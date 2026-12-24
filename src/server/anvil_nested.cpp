// SPDX-License-Identifier: AGPL-3.0-only
#include "anvil_nested.hpp"
#include <circuit/gameplay/items.hpp>
#include <algorithm>
#include <array>
#include <format>
#include <utility>

namespace circuit::server::anvil::nested {
using protocol::nbt::Tag;
using protocol::nbt::TagType;

std::optional<Layout> layout(std::string_view key) {
    if (key == "container") return Layout::indexed;
    if (key == "bundle_contents") return Layout::dense;
    if (key == "charged_projectiles") return Layout::charged;
    if (key == "use_remainder") return Layout::single;
    return {};
}

std::size_t nesting(const Tag& tag) {
    std::size_t levels{};
    if (tag.type() == TagType::list) {
        if (tag.element() == TagType::list || tag.element() == TagType::compound) {
            for (const auto& item : tag.items()) levels = std::max(levels, nesting(item) + 1);
        } else levels = !tag.items().empty();
    } else if (tag.type() == TagType::compound) {
        for (const auto& key : tag.keys()) levels = std::max(levels, nesting(*tag.find(key)) + 1);
    }
    return levels;
}

namespace {
// Protocol stacks allow sixteen nested components. Indexed saves use
// Int slots 0 through 255. Charges use the shared budget directly.
constexpr auto max_slots = list_limit(Layout::indexed);
constexpr unsigned max_depth = 16;

bool consume(Cursor& cursor, Layout form, std::size_t slots) {
    if (!cursor.budget || cursor.depth >= max_depth || slots > list_limit(form) || slots > cursor.budget->slots) return false;
    cursor.budget->used = true;
    cursor.budget->slots -= slots;
    ++cursor.depth;
    return true;
}

bool stack_fields(const Tag& value) {
    if (value.type() != TagType::compound) return false;
    for (const auto& key : value.keys())
        if (key != "id" && key != "count" && key != "components") return false;
    const auto* id = value.find("id");
    const auto* count = value.find("count");
    return id && id->type() == TagType::string && (!count || count->type() == TagType::int_);
}

} // namespace

std::expected<protocol::Bytes, std::string> Stacks::read(Layout form, const Tag& value, Cursor cursor, const Load& load) const {
    std::array<const Tag*, max_slots> items{};
    std::size_t count{};
    if (form == Layout::single) {
        items[count++] = &value;
    } else {
        if (value.type() != TagType::list || value.items().size() > list_limit(form) ||
            (value.element() != TagType::compound && value.element() != TagType::end))
            return std::unexpected("invalid nested item list");
        if (form != Layout::indexed) count = value.items().size();
        else for (const auto& row : value.items()) {
            const auto* slot = row.find("slot");
            const auto* item = row.find("item");
            if (row.keys().size() != 2 || !item || !slot || slot->type() != TagType::int_ ||
                slot->integer() < 0 || slot->integer() >= static_cast<std::int64_t>(max_slots))
                return std::unexpected("invalid nested container slot");
            const auto i = static_cast<std::size_t>(slot->integer());
            if (items[i]) return std::unexpected("duplicate nested container slot");
            items[i] = item;
            count = std::max(count, i + 1);
        }
    }
    if (!consume(cursor, form, count)) return std::unexpected("nested item depth or slot limit");
    cursor.loose_count = form != Layout::indexed;
    const auto available = cursor.budget->bytes;
    protocol::Writer writer;
    if (form != Layout::single) writer.varint(static_cast<std::int32_t>(count));
    for (std::size_t i = 0; i < count; ++i) {
        const auto* item = form == Layout::indexed || form == Layout::single ? items[i] : &value.items()[i];
        if (!item) {
            writer.varint(0);
            continue;
        }
        if (!stack_fields(*item)) return std::unexpected("invalid nested item fields");
        auto stack = load(*item, cursor);
        if (!stack) return std::unexpected(stack.error());
        const auto* info = gameplay::items::info(stack->item);
        const auto wire = info ? tables.item_id(info->name) : std::nullopt;
        if (!wire || !*wire || stack->empty()) return std::unexpected("unavailable nested item");
        if (writer.bytes().size() > available || stack->components.value_bytes() > available - writer.bytes().size())
            return std::unexpected("nested item byte limit");
        writer.varint(stack->count).varint(*wire);
        const auto parts = gameplay::items::split_damage(*stack);
        if (!parts) return std::unexpected("invalid nested item damage");
        codec.write(writer, parts->damage, parts->rest);
    }
    if (writer.bytes().size() > available) return std::unexpected("nested item byte limit");
    // Descendant bytes are already included in the finished parent.
    cursor.budget->bytes = available - writer.bytes().size();
    return writer.take();
}

std::expected<Tag, std::string> Stacks::write(Layout form, std::span<const std::byte> bytes, Cursor cursor, const Save& save) const {
    if (bytes.size() > max_bytes) return std::unexpected("nested item byte limit");
    protocol::Reader reader(bytes);
    const auto n = form == Layout::single ? protocol::Decoded<std::int32_t>(1) : reader.varint();
    if (!n || *n < 0 || !consume(cursor, form, static_cast<std::size_t>(*n)))
        return std::unexpected("nested item depth or slot limit");
    cursor.loose_count = form != Layout::indexed;
    auto list = Tag::list(TagType::end);
    bool empties{};
    for (std::int32_t i = 0; i < *n; ++i) {
        const auto count = reader.varint();
        if (!count || *count < 0 || *count > contracts::max_stack_size) return std::unexpected("invalid nested item count");
        if (!*count && form == Layout::indexed && i + 1 < *n) continue;
        if (!*count && cursor.lost && form != Layout::single) {
            if (!empties) cursor.lost->push_back("empty slots");
            empties = true;
            continue;
        }
        if (!*count) return std::unexpected("unrepresentable empty nested slot");
        const auto wire = reader.varint();
        const auto name = wire && *wire > 0 ? tables.item_name(*wire) : std::nullopt;
        const auto id = name ? gameplay::items::by_name(*name) : std::nullopt;
        if (!id) return std::unexpected("unknown nested item id");
        auto patch = codec.read(reader, context);
        if (!patch) return std::unexpected(patch.error());
        contracts::ItemStack stack{*id, static_cast<std::uint8_t>(*count), 0, std::move(patch->rest)};
        if (!cursor.lost && form == Layout::indexed && *count > gameplay::items::max_stack(stack))
            return std::unexpected("nested item exceeds stack limit");
        if ((patch->damage == 0 && gameplay::items::info(stack.item)->max_damage) ||
            !gameplay::items::assign_damage(stack, codec.protocol(), patch->damage)) {
            if (!cursor.lost) return std::unexpected("invalid nested item damage");
            cursor.lost->push_back(std::format("minecraft:damage of {} (invalid value)", *name));
        }
        auto item = Tag::compound();
        item.set("id", Tag::string(std::string(*name)));
        item.set("count", Tag::int_(*count));
        if (auto ok = save(item, stack, cursor); !ok) return std::unexpected(ok.error());
        if (form == Layout::single) {
            if (reader.remaining()) return std::unexpected("trailing nested item bytes");
            return item;
        }
        if (form == Layout::indexed) {
            auto row = Tag::compound();
            row.set("slot", Tag::int_(i));
            row.set("item", std::move(item));
            list.push(std::move(row));
        } else list.push(std::move(item));
    }
    if (reader.remaining()) return std::unexpected("trailing nested item bytes");
    return list;
}

} // namespace circuit::server::anvil::nested
