// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include "../../src/server/wire.hpp"
#include "../../src/view/item_numbers.hpp"
#include <circuit/gameplay/items.hpp>
#include <circuit/protocol/content.hpp>
#include <stdexcept>

namespace circuit::test {
namespace {
namespace items = gameplay::items;

CIRCUIT_TEST("inventory item numbers match the named registry in each release") {
    for (int version : {769, 772, 769}) {
        const auto& tables = *protocol::ContentTables::for_protocol(version);
        for (std::uint16_t item = 1; item <= items::max_id; ++item)
            require(view::wire_item_number(tables, item) == tables.item_id(items::info(item)->name),
                    "including items absent from one release");
        require(!view::wire_item_number(tables, 0) && !view::wire_item_number(tables, UINT16_MAX),
                "invalid rule ids have no wire number");
    }
}

CIRCUIT_TEST("creative input projects damage once and inventory output writes its original VarInt once") {
    for (int version : {769, 772}) {
        const server::Wire wire(version);
        const auto& tables = *protocol::ContentTables::for_protocol(version);
        const auto creative = wire.ids().id(protocol::State::play, protocol::Bound::serverbound, "set_creative_mode_slot");
        const auto slot = wire.ids().id(protocol::State::play, protocol::Bound::clientbound, "container_set_slot");
        const auto parse = [&](std::int32_t item, std::int32_t raw, int limit) {
            protocol::Writer input;
            input.i16(36).varint(1).varint(item).varint(limit ? 2 : 1).varint(0);
            const auto add = [&](int type, int value) {
                input.varint(type);
                if (version == 772) input.varint(static_cast<int>(protocol::Writer{}.varint(value).bytes().size()));
                input.varint(value);
            };
            if (limit) add(2, limit);
            add(3, raw);
            protocol::Reader r(input.bytes());
            const auto packet = wire.parse_play(creative, r);
            require(packet && *packet && !r.remaining(), "full creative slot");
            return std::get<server::intent::CreativeSlot>(**packet);
        };
        const auto check = [&](std::uint16_t kind, int raw, int limit, int effective) {
            const auto item = tables.item_id(items::info(kind)->name).value();
            const auto input = parse(item, raw, limit);
            require(input.refused.empty() && input.damage == effective, "projected wear");
            const contracts::ItemStack stack{kind, 1, static_cast<std::uint16_t>(effective), input.components};
            require(items::raw_damage(stack) == raw, "game rules can inspect original damage");
            protocol::Writer output, expected;
            wire.container_slot(output, 0, 1, 36, {item, 1, input.damage, input.components});
            const bool inherited = !raw && items::info(kind)->max_damage;
            expected.varint(slot).varint(0).varint(1).i16(36).varint(1).varint(item)
                    .varint((limit ? 1 : 0) + (inherited ? 0 : 1)).varint(0);
            if (limit) expected.varint(2).varint(limit);
            if (!inherited) expected.varint(3).varint(raw);
            require(output.bytes() == expected.bytes(), "one delta per component in ascending order");
            return server::WireStack{item, 1, input.damage, input.components};
        };
        check(items::stone, 0, 0, 0);
        check(items::flint_and_steel, 0, 0, 0);
        check(items::flint_and_steel, 12, 0, 12);
        auto extra = check(items::flint_and_steel, INT32_MAX, 20, 20);
        --extra.damage;
        bool refused = false;
        try {
            protocol::Writer output;
            wire.container_slot(output, 0, 1, 36, extra);
        } catch (const std::invalid_argument&) { refused = true; }
        require(refused, "a contradictory extra value cannot reach the client");
        require(!parse(extra.item, 65536, 70000).refused.empty(), "an effective counter that would wrap cannot be admitted");
    }
}
} // namespace
} // namespace circuit::test
