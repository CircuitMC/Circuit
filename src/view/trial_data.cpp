// SPDX-License-Identifier: AGPL-3.0-only
#include "trial_data.hpp"
#include "../server/item_argument.hpp"
#include "../server/storage_order.hpp"
#include "../server/trial_data.hpp"
#include <circuit/gameplay/world_types.hpp>
#include <circuit/protocol/content.hpp>

namespace circuit::view {
namespace {
using protocol::nbt::Tag;

server::TrialWriteItem writer(const server::Wire& wire, bool client) {
    return [&wire, client](const contracts::ItemStack& stack) -> std::optional<Tag> {
        const auto* tables = protocol::ContentTables::for_protocol(wire.protocol());
        const auto* info = gameplay::items::info(stack.item);
        if (!tables || !info || !tables->item_id(info->name)) return {};
        auto data = server::item_components(stack, *tables, wire.components(), wire.component_context(),
                                            server::ItemComponentUse::inspection);
        if (!data && !client) return {};
        auto item = Tag::compound();
        item.set("count", Tag::int_(stack.count));
        if (data && !data->keys().empty()) item.set("components", std::move(*data));
        item.set("id", Tag::string(std::string(info->name)));
        return item;
    };
}
} // namespace

Tag trial_data(const contracts::trial::Record& record, gameplay::BlockState state, const server::Wire& wire) {
    const auto tag = server::write_trial_cell(record, state, true, writer(wire, true));
    if (!tag) throw std::logic_error("invalid visible trial data");
    return server::storage_order(*tag, false, false);
}

std::optional<Tag> saved_trial_data(const gameplay::BlockEntity& be, contracts::BlockPos pos, const server::Wire& wire) {
    auto tag = server::save_trial_cell(be.trial, writer(wire, false));
    if (!tag || !be.components.empty()) return {};
    if (wire.protocol() == 772) tag->set("components", Tag::compound());
    tag->set("x", Tag::int_(pos.x));
    tag->set("y", Tag::int_(pos.y));
    tag->set("z", Tag::int_(pos.z));
    tag->set("id", Tag::string(be.trial.spawner() ? "minecraft:trial_spawner" : "minecraft:vault"));
    return server::storage_order(*tag, false, false);
}
} // namespace circuit::view
