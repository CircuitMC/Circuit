// SPDX-License-Identifier: AGPL-3.0-only
#include "pot_data.hpp"
#include "../server/item_argument.hpp"
#include "../server/storage_order.hpp"
#include <circuit/gameplay/decorated_pot.hpp>
#include <circuit/gameplay/items.hpp>
#include <circuit/protocol/content.hpp>

namespace circuit::view {

std::optional<protocol::nbt::Tag> excavation_data(const contracts::Brushable& treasure, const server::Wire& wire,
                                                   std::optional<contracts::BlockPos> pos) {
    using namespace protocol::nbt;
    if (!treasure || !treasure->valid(wire.protocol())) return {};
    auto tag = Tag::compound();
    if (const auto& stack = treasure->item; !stack.empty()) {
        const auto* tables = protocol::ContentTables::for_protocol(wire.protocol());
        const auto* info = gameplay::items::info(stack.item);
        if (!info || !tables || !tables->item_id(info->name)) return {};
        const auto fields = server::item_components(stack, *tables, wire.components(), wire.component_context(),
                                                    server::ItemComponentUse::inspection);
        if (!fields) return {};
        auto item = Tag::compound();
        if (!fields->keys().empty()) item.set("components", server::storage_order(*fields, false, false));
        item.set("count", Tag::int_(stack.count));
        item.set("id", Tag::string(std::string(info->name)));
        tag.set("item", std::move(item));
    }
    if (pos) {
        if (!treasure->table.empty()) {
            tag.set("LootTable", Tag::string(treasure->table));
            if (treasure->seed) tag.set("LootTableSeed", Tag::long_(treasure->seed));
        }
        tag.set("x", Tag::int_(pos->x)); tag.set("y", Tag::int_(pos->y)); tag.set("z", Tag::int_(pos->z));
        tag.set("id", Tag::string("minecraft:brushable_block"));
        if (wire.protocol() == 772) tag.set("components", Tag::compound());
    } else if (treasure->face) tag.set("hit_direction", Tag::byte(static_cast<std::int8_t>(*treasure->face)));
    return tag;
}

std::optional<protocol::nbt::Tag> pot_data(const gameplay::BlockEntity& box, const server::Wire& wire,
                                           std::optional<contracts::BlockPos> pos) {
    using namespace protocol::nbt;
    const auto* tables = protocol::ContentTables::for_protocol(wire.protocol());
    if (!tables || !box.pot_sherds || box.slots.size() != 1) return {};
    const auto fields = [&](const contracts::ItemStack& item) {
        return server::item_components(item, *tables, wire.components(), wire.component_context(),
                                       server::ItemComponentUse::inspection);
    };
    auto tag = Tag::compound();
    if (const auto& stack = box.slots.front(); !stack.empty()) {
        const auto values = fields(stack);
        if (!values && pos) return {};
        // An opaque component outside the inspection codec must not
        // invent a stack on the client or hide the visible pot faces.
        if (values) {
            auto item = Tag::compound();
            if (!values->keys().empty()) item.set("components", server::storage_order(*values, false, false));
            item.set("count", Tag::int_(stack.count));
            item.set("id", Tag::string(std::string(gameplay::items::info(stack.item)->name)));
            tag.set("item", std::move(item));
        }
    }
    if (pos && (wire.protocol() == 772 || !box.components.empty())) {
        auto extra = fields({gameplay::items::decorated_pot, 1, 0, box.components});
        if (!extra) return {};
        tag.set("components", server::storage_order(*extra, false, false));
    }
    if (*box.pot_sherds != gameplay::brick_sides) {
        auto list = Tag::list(TagType::string);
        for (auto item : *box.pot_sherds) {
            const auto* info = gameplay::items::info(item);
            if (!info || !tables->item_id(info->name)) return {};
            list.push(Tag::string(std::string(info->name)));
        }
        tag.set("sherds", std::move(list));
    }
    if (pos) {
        tag.set("x", Tag::int_(pos->x));
        tag.set("y", Tag::int_(pos->y));
        tag.set("z", Tag::int_(pos->z));
        tag.set("id", Tag::string("minecraft:decorated_pot"));
        if (box.loot) {
            if (!box.valid_loot()) return {};
            tag.set("LootTable", Tag::string(std::string(box.loot.id())));
            if (box.loot.seed) tag.set("LootTableSeed", Tag::long_(box.loot.seed));
        }
    }
    return tag;
}

} // namespace circuit::view
