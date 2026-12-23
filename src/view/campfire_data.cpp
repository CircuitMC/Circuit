// SPDX-License-Identifier: AGPL-3.0-only
#include "campfire_data.hpp"
#include "../server/item_argument.hpp"
#include "../server/storage_order.hpp"
#include <circuit/gameplay/items.hpp>
#include <circuit/protocol/content.hpp>

namespace circuit::view {

std::optional<protocol::nbt::Tag> campfire_data(std::span<const contracts::ItemStack> slots, const server::Wire& wire,
                                                const gameplay::BlockEntity* full, contracts::BlockPos pos) {
    using namespace protocol::nbt;
    const auto* tables = protocol::ContentTables::for_protocol(wire.protocol());
    if (!tables || slots.size() != 4 || (full && (!full->campfire || !full->valid_campfire()))) return {};
    const auto fields = [&](const contracts::ItemStack& item) {
        return server::item_components(item, *tables, wire.components(), wire.component_context(),
                                       server::ItemComponentUse::inspection);
    };
    const bool modern = wire.protocol() == 772;
    auto tag = Tag::compound();
    if (full && (modern || !full->components.empty())) {
        auto extra = fields({gameplay::items::campfire, 1, 0, full->components});
        if (!extra) return {};
        tag.set("components", server::storage_order(*extra, false, false));
    }
    if (full) {
        tag.set("x", Tag::int_(pos.x));
        tag.set("y", Tag::int_(pos.y));
    }
    auto list = Tag::list(TagType::compound);
    for (std::size_t index = 0; index < slots.size(); ++index) {
        const auto& stack = slots[index];
        if (stack.empty()) continue;
        const auto* info = gameplay::items::info(stack.item);
        if (!info || !tables->item_id(info->name)) return {};
        const auto values = fields(stack);
        if (!values && full) return {};
        auto item = Tag::compound();
        const auto extra = [&] {
            if (values && !values->keys().empty()) item.set("components", server::storage_order(*values, false, false));
        };
        if (modern) extra();
        item.set("count", Tag::int_(stack.count));
        item.set("Slot", Tag::byte(static_cast<std::int8_t>(index)));
        if (!modern) extra();
        item.set("id", Tag::string(std::string(info->name)));
        list.push(std::move(item));
    }
    tag.set("Items", list.items().empty() ? Tag::list(TagType::end) : std::move(list));
    // The tile update omits both arrays, including while food is cooking.
    if (full) {
        const auto& times = *full->campfire;
        tag.set("z", Tag::int_(pos.z));
        tag.set("CookingTimes", Tag::int_array({times.progress.begin(), times.progress.end()}));
        tag.set("CookingTotalTimes", Tag::int_array({times.total.begin(), times.total.end()}));
        tag.set("id", Tag::string("minecraft:campfire"));
    }
    return tag;
}

} // namespace circuit::view
