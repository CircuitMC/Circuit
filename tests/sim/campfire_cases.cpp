// SPDX-License-Identifier: AGPL-3.0-only
#include "dispenser_fixture.hpp"
#include <circuit/gameplay/campfire.hpp>

namespace {
using namespace circuit::test;
constexpr PlayerKey user{8, 9};
constexpr BlockPos hearth{8, 64, 8}, floor_pos{8, 63, 8};
constexpr auto versions = {"java-1.21.4", "java-1.21.8"};

struct Kitchen : dispenser::Rack {
    explicit Kitchen(const char* version) : Rack(version, DimensionId::overworld) {
        auto data = std::make_shared<GameData>();
        data->cooking.push_back({recipes::Cooking::Kind::smelting, "hot", {{items::beef}}, {items::apple, 1}, 1, 1});
        data->cooking.push_back({recipes::Cooking::Kind::campfire, "steak", {{items::beef}}, {items::cooked_beef, 1}, 0, 3});
        data->cooking.push_back({recipes::Cooking::Kind::campfire, "fish", {{items::cod}}, {items::cooked_cod, 1}, 0, 5});
        options.data = std::move(data);
        open(strict->dump());
        step({place({6, 63, 8}, blocks::stone()), PlayerPresence{user, {6.5, 64, 8.5}}, PlayerMode{user, 0}});
    }
    BlockState state(std::string_view name, std::vector<registry::Property> props = {}) const {
        const auto id = registry::find_block(bundle.schema.content_release, name).value();
        return BlockState::registered(props.empty() ? registry::block(id).default_state :
                                      registry::state_of(id, props).value());
    }
    BlockState stove(bool lit, bool water = false, bool hay = false) const {
        return state("campfire", {{"facing", "east"}, {"lit", lit ? "true" : "false"},
                                   {"signal_fire", hay ? "true" : "false"}, {"waterlogged", water ? "true" : "false"}});
    }
    PlayerUse use(bool placing = false, std::uint8_t slot = hotbar_first) const {
        PlayerUse command{user, slot, placing ? floor_pos : hearth, Direction::up,
                          Direction::east, Direction::east, false, true, 3, 3};
        command.place_campfire_only = placing;
        command.cook_only = !placing;
        return command;
    }
    BlockEntity at() const { return strict->block_entity(level, hearth).value().value(); }
    auto food() const { return of_kind(strict->events(), TraceKind::campfire_slot); }
    std::vector<ItemStack> drops() const {
        std::vector<ItemStack> stacks;
        for (auto& e : of_kind(strict->events(), TraceKind::entity_spawned))
            if (const auto birth = strict->appearance(level, {e.a}); birth && birth->kind == EntityKind::item)
                stacks.push_back(birth->item().stack);
        return stacks;
    }
};

CIRCUIT_TEST("campfire accepts four foods independently, cooks on its own clock and retains spent timers") {
    for (auto version : versions) {
        Kitchen m(version);
        const auto beef = named(items::beef, 3, "raw", 0, m.bundle.protocol);
        auto cod = m.use(false, offhand_slot);
        m.step({place(floor_pos, blocks::stone()), SetPlayerSlot{user, hotbar_first, {items::campfire, 1}}, m.use(true),
                SetPlayerSlot{user, hotbar_first, beef}, SetPlayerSlot{user, offhand_slot, {items::cod, 2}},
                m.use(), cod, m.use(), cod, m.use()});
        const auto be = m.at();
        require(m.strict->block(m.level, hearth) == m.stove(true) && m.food().size() == 4 &&
                be.campfire->progress == std::array{1, 1, 1, 1} && be.campfire->total == std::array{3, 5, 3, 5},
                "first free slot and only campfire recipes");
        require(be.slots[0].components == beef.components && be.slots[0].count == 1 &&
                m.strict->player(user)->slots[hotbar_first].count == 1 &&
                m.strict->player(user)->slots[offhand_slot].empty(), "full campfire refuses the fifth item");
        const auto cold = m.step();
        require(m.food().empty() && m.drops().empty(), "only clocks change");
        m.open(cold);
        m.step();
        require(m.drops() == std::vector<ItemStack>(2, {items::cooked_beef, 1}) &&
                m.at().slots[0].empty() && m.at().slots[2].empty() && m.food().size() == 2 &&
                m.at().campfire->progress == std::array{3, 3, 3, 3}, "ordered ejection with fresh results");
        m.step({m.use()});
        require(m.at().campfire->progress == std::array{1, 4, 3, 4}, "only the reused timer resets");
        m.step();
        require(m.drops() == std::vector<ItemStack>(2, {items::cooked_cod, 1}), "second recipe duration");
        m.step({place(hearth, m.stove(false))});
        require(m.at().campfire->progress == std::array{0, 3, 1, 3}, "empty and occupied slots cool");
    }
}

CIRCUIT_TEST("campfire water, hay and replacement preserve the current food until removal") {
    for (auto version : versions) {
        Kitchen m(version);
        auto place_ordinary = m.use(true);
        place_ordinary.place_campfire_only = false;
        m.step({place(floor_pos, m.state("hay_block")), place(hearth, blocks::water_source()),
                SetPlayerSlot{user, hotbar_first, {items::campfire, 1}}, place_ordinary,
                SetPlayerSlot{user, hotbar_first, {items::cod, 1}}, m.use()});
        const auto first = m.at();
        require(m.strict->block(m.level, hearth) == m.stove(false, true, true) &&
                first.campfire->progress[0] == 0 && first.slots[0].item == items::cod, "insert while wet");
        m.step({place(floor_pos, blocks::stone())});
        require(m.strict->block(m.level, hearth) == m.stove(false, true) && m.at() == first, "only smoke changes");
        m.step({place(hearth, blocks::air())});
        require(m.drops() == std::vector<ItemStack>{{items::cod, 1}}, "removal spills uncooked input");
    }
}

CIRCUIT_TEST("imported campfire clocks wrap, clamp and eject unknown stacks without guessing a recipe") {
    for (auto version : versions) {
        Kitchen m(version);
        auto cold = m.step({place(hearth, m.stove(false))});
        auto& box = cold.level(m.level).block_entities.at(0).second;
        box.campfire->progress = {100, 1, -10, 5};
        box.campfire->total = {15, 3, 600, 2};
        m.open(cold);
        m.step();
        require(m.at().campfire->progress == std::array{15, 0, -10, 2}, "clamp after cooling");
        box.campfire->progress = {INT32_MAX, 1, 1, -3};
        box.campfire->total = {1, 2, 2, -1};
        box.slots = {{items::cod, 1}, {items::stone, 3}, {items::cod, 2}, {items::apple, 1}};
        m.open(cold);
        m.step({place(hearth, m.stove(true))});
        require(m.at().campfire->progress == std::array{INT32_MIN, 2, 2, -2} &&
                m.drops() == std::vector<ItemStack>{{items::stone, 3}, {items::cooked_cod, 1}},
                "signed wrap and no multiplication by the stored count");
        m.step();
        require(m.drops() == std::vector<ItemStack>{{items::apple, 1}}, "negative total remains signed");
    }
}
} // namespace
