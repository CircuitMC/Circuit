// SPDX-License-Identifier: AGPL-3.0-only
#include "column_fixture.hpp"
#include "../support/scenario.hpp"
#include <circuit/server/anvil.hpp>
#include <circuit/gameplay/reward_loot.hpp>
#include <circuit/gameplay/decorated_pot.hpp>

namespace {
using namespace circuit::test;
namespace fixture = circuit::test::column_fixture;
namespace anvil = circuit::server::anvil;
using fixture::Tag;
using fixture::TagType;

CIRCUIT_TEST("Anvil preserves unopened bonus chests separately from the creation option") {
    constexpr BlockPos at{0, 0, 0};
    constexpr circuit::entity::Uuid space{54, 13};
    for (auto id : {"java-1.21.4", "java-1.21.8"}) for (bool requested : {false, true}) {
        const auto& bundle = **BundleRegistry::select_for_replay(id, portal_rules);
        WorldDump world;
        world.entity_namespace = space;
        world.next_entity_id = 1;
        auto& level = world.level(DimensionId::overworld);
        level.chunks.push_back({.pos = {0, 0}});
        level.blocks.emplace_back(at, blocks::chest().raw());
        level.next_block_entity_order = 1;
        auto& be = level.block_entities.emplace_back(at, BlockEntity{}).second;
        be.kind = BlockType::chest;
        be.slots.resize(27);
        be.loot = {DeferredLoot::Table::spawn_bonus_chest, -57};
        const anvil::ExportOptions out{.expected_entity_namespace = space, .bonus_chest = requested};
        const anvil::ImportOptions in{.entity_namespace = space, .read_flat_biome = true};
        fixture::Directory dir;
        const auto path = dir.root / "sealed";
        const auto saved = anvil::export_world(world, bundle, path, out);
        require(saved.has_value(), saved ? "" : saved.error());
        const auto column = fixture::read(path);
        const auto& row = column.find("block_entities")->items().at(0);
        require(!row.find("Items") && row.find("LootTable") && row.find("LootTableSeed") &&
                *row.find("LootTable") == Tag::string("minecraft:chests/spawn_bonus_chest") &&
                *row.find("LootTableSeed") == Tag::long_(-57), "deferred state without slots");
        const auto loaded = anvil::import_world(path, bundle, in);
        require(loaded && loaded->report.bonus_chest == requested &&
                loaded->state.overworld().block_entities.at(0).second.loot == be.loot, "independent table and option");
        const auto malformed = [&](const char* field, Tag value, bool sealed) {
            auto sample = fixture::basic(bundle.data_version);
            for (const auto& part : column.find("sections")->items()) {
                if (part.find("Y")->integer() != 0) continue;
                auto section = Tag::compound();
                section.set("Y", Tag::byte(0));
                section.set("block_states", *part.find("block_states"));
                sample.set("sections", Tag::list(TagType::compound)).push(std::move(section));
            }
            auto chest = row;
            chest.set(field, std::move(value));
            sample.set("block_entities", Tag::list(TagType::compound)).push(std::move(chest));
            fixture::write(path, sample);
            auto tolerant = in;
            tolerant.unsupported = anvil::Unsupported::substitute;
            require(!anvil::import_world(path, bundle, in), "ambiguous loot must not silently become empty");
            const auto read = anvil::import_world(path, bundle, tolerant);
            require(read && fixture::names(read->report, " block ", "minecraft:chest"), read ? "a named chest" : read.error());
            const auto& box = read->state.overworld().block_entities.at(0).second;
            require(sealed == (box.loot == be.loot) && box.slots.size() == 27, "sealed where its table is known");
        };
        malformed("Items", Tag::list(TagType::compound), true);
        malformed("LootTableSeed", Tag::int_(1), false);
        malformed("LootTable", Tag::string("example:chests/other"), false);
        // The official servers leave out a zero seed and draw at the opening.
        malformed("lock", Tag::string("key"), true);
        struct EmptyTable final : circuit::gameplay::RewardTable {
            const std::string& sequence() const noexcept override {
                static const std::string empty;
                return empty;
            }
            circuit::gameplay::SequenceIdHash sequence_hash() const noexcept override { return {}; }
            std::optional<std::vector<ItemStack>> roll(const circuit::gameplay::GameData&, circuit::gameplay::RewardRandom&,
                                                        const circuit::gameplay::RewardContext&) const override {
                return std::vector<ItemStack>{};
            }
        };
        circuit::gameplay::GameData game;
        game.reward_tables.emplace("lab:treasure", std::make_shared<EmptyTable>());
        be.loot = {DeferredLoot::Table::named, 472, "lab:treasure"};
        const auto named = dir.root / "named";
        require(anvil::export_world(world, bundle, named, out).has_value(), "named chest");
        require(!anvil::import_world(named, bundle, in), "missing table");
        auto selected = in;
        selected.loot_data = &game;
        const auto round = anvil::import_world(named, bundle, selected);
        require(round && round->state.overworld().block_entities.front().second.loot == be.loot, "keep table and seed");
        if (!requested) {
            const auto type = registry::find_block(bundle.schema.content_release, "decorated_pot").value();
            const auto pot = BlockState::registered(registry::block(type).default_state);
            for (auto state : {blocks::dispenser(Direction::north), blocks::dispenser(Direction::east, true),
                               blocks::hopper(), blocks::shulker_box(Direction::up), pot}) {
                auto copy = world;
                auto& part = copy.level(DimensionId::overworld);
                part.blocks.front().second = state.raw();
                auto& box = part.block_entities.front().second;
                box.kind = state.type();
                if (state == pot) box.pot_sherds = brick_sides;
                if (state.is(BlockType::hopper)) box.cooldown = -1;
                box.slots.resize(state == pot ? 1 : container_size(box.kind));
                const auto location = dir.root / std::to_string(state.raw());
                require(anvil::export_world(copy, bundle, location, out).has_value(), "unopened structure container");
                const auto tags = fixture::read(location);
                const auto& tag = tags.find("block_entities")->items().front();
                require(!tag.find("Items") && !tag.find("item") && tag.find("LootTable") && tag.find("LootTableSeed"),
                        "no conflicting empty inventory");
                const auto read = anvil::import_world(location, bundle, selected);
                require(read && read->report.unsupported.empty(), read ? "named host" : read.error());
                const auto& after = read->state.overworld().block_entities.front().second;
                require(after.kind == box.kind && after.pot_sherds == box.pot_sherds && after.loot == box.loot &&
                        after.slots == box.slots && after.cooldown == box.cooldown, "the seed and capacity survive");
                if (state == pot) {
                    box.components = circuit::test::named(items::decorated_pot, 1, "Find", 0, bundle.protocol).components;
                    box.loot.seed = -472;
                    const auto marked = dir.root / "marked-pot";
                    require(anvil::export_world(copy, bundle, marked, out).has_value(), "sealed pot with a name");
                    const auto back = anvil::import_world(marked, bundle, selected);
                    require(back && back->state.overworld().block_entities.front().second == box,
                            "the name and signed seed survive together on a usable pot");
                }
            }
        }
        be.loot = {};
        const auto opened = dir.root / "opened";
        require(anvil::export_world(world, bundle, opened, out).has_value(), "empty after opening");
        const auto again = anvil::import_world(opened, bundle, in);
        require(again && again->report.bonus_chest == requested &&
                !again->state.overworld().block_entities.at(0).second.loot, "creation cannot reseal the chest");
    }
}
} // namespace
