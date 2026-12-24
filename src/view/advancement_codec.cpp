// SPDX-License-Identifier: AGPL-3.0-only
#include "wire_ids.hpp"
#include "../server/item_text.hpp"
#include <stdexcept>

namespace circuit::server {

Bytes Wire::update_advancements(const RecipeBook& book, const PlayerBook& player, const AdvancementDelta& delta,
                                const std::function<std::int32_t(std::uint16_t)>& item) const {
    protocol::Writer w;
    const auto size = [&](const auto& list) { w.varint(static_cast<std::int32_t>(list.size())); };
    w.boolean(delta.reset);
    size(delta.added);
    for (auto i : delta.added) {
        const auto& node = book.advancements.at(i);
        w.string(node.id).boolean(!node.parent.empty());
        if (!node.parent.empty()) w.string(node.parent);
        w.boolean(node.display.has_value());
        if (const auto& display = node.display) {
            protocol::nbt::write_network(w, item_metadata::display_text(display->title, protocol_));
            protocol::nbt::write_network(w, item_metadata::display_text(display->description, protocol_));
            const auto& icon = display->icon;
            slot(w, {item(icon.item), icon.count, icon.damage, icon.components});
            const bool background = !display->background.empty();
            w.varint(display->frame).i32(background | (display->toast << 1) | (display->hidden << 2));
            if (background) w.string(display->background);
            w.f32(display->x).f32(display->y);
        }
        size(node.requirements);
        for (const auto& group : node.requirements) {
            size(group);
            for (auto k : group) w.string(node.criteria.at(k).name);
        }
        w.boolean(node.telemetry);
    }
    size(delta.removed);
    for (auto i : delta.removed) w.string(book.advancements.at(i).id);
    size(delta.progress);
    for (auto i : delta.progress) {
        const auto& node = book.advancements.at(i);
        w.string(node.id);
        size(node.criteria);
        for (std::size_t k = 0; k < node.criteria.size(); ++k) {
            const auto it = player.acquired.find({i, k});
            w.string(node.criteria[k].name).boolean(it != player.acquired.end());
            if (it != player.acquired.end()) w.i64(it->second);
        }
    }
    if (protocol_ == 772) w.boolean(delta.notify);
    return packet(id_->update_advancements, w);
}

Bytes Wire::select_advancements_tab(std::optional<std::string_view> id) const {
    protocol::Writer w;
    w.boolean(id.has_value());
    if (id) w.string(*id);
    return packet(id_->select_advancements_tab, w);
}
} // namespace circuit::server
