// SPDX-License-Identifier: AGPL-3.0-only
#include "column_fixture.hpp"
#include "../support/scenario.hpp"
#include "../../src/server/item_argument.hpp"
#include <circuit/server/anvil.hpp>

namespace {
using namespace circuit::test;
namespace fixture = circuit::test::column_fixture;
namespace anvil = circuit::server::anvil;
namespace wire = circuit::protocol;
using fixture::Tag;
constexpr circuit::entity::Uuid space{42, 44};

CIRCUIT_TEST("Anvil preserves stew component defaults, removals and repeated effects on both releases") {
    for (auto id : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        const auto& codec = *wire::ComponentCodec::for_protocol(bundle.protocol);
        const auto& tables = *wire::ContentTables::for_protocol(bundle.protocol);
        std::vector<ItemStack> slots;
        for (auto text : {"suspicious_stew[suspicious_stew_effects=[{id:speed,duration:10},{id:speed,duration:20}]]",
                          "suspicious_stew[suspicious_stew_effects=[{id:night_vision}]]",
                          "suspicious_stew[!suspicious_stew_effects]", "suspicious_stew[suspicious_stew_effects=[]]",
                          "stone[suspicious_stew_effects=[]]"})
            slots.push_back(circuit::server::item_argument(text, tables, codec, {}).value().stack);
        slots.resize(27);
        WorldDump state;
        state.entity_namespace = space;
        state.next_entity_id = 1;
        auto& level = state.level(DimensionId::overworld);
        level.chunks.push_back({.pos = {0, 0}});
        constexpr BlockPos origin{0, 0, 0};
        level.blocks.emplace_back(origin, blocks::chest(Direction::north).raw());
        level.block_entities.emplace_back(origin, BlockEntity{.kind = BlockType::chest, .slots = slots});
        fixture::Directory dir;
        const auto path = dir.root / "world";
        const auto out = anvil::export_world(state, bundle, path, {.expected_entity_namespace = space});
        require(out.has_value(), out ? "" : out.error());
        const auto column = fixture::read(path);
        const auto& rows = column.find("block_entities")->items().at(0).find("Items")->items();
        const auto key = "minecraft:suspicious_stew_effects";
        const auto& mixed = rows.at(0).find("components")->find(key)->items();
        require(mixed.size() == 2 && *mixed[0].find("duration") == Tag::int_(10) &&
                *mixed[1].find("duration") == Tag::int_(20), "both ordered durations");
        const auto& night = rows.at(1).find("components")->find(key)->items().at(0);
        require(night.keys().size() == 1 && *night.find("id") == Tag::string("minecraft:night_vision"), "omitted 160 ticks");
        require(*rows.at(2).find("components")->find("!minecraft:suspicious_stew_effects") == Tag::compound() &&
                !rows.at(3).find("components") && rows.at(4).find("components")->find(key)->items().empty(), "three distinct forms");
        const auto back = anvil::import_world(path, bundle, {.entity_namespace = space});
        require(back.has_value(), back ? "" : back.error());
        const auto* block = block_entity_at(back->state, origin);
        require(block && block->slots == slots, "exact stacks");
    }
}

} // namespace
