// SPDX-License-Identifier: AGPL-3.0-only
#include "dispenser_fixture.hpp"
#include <circuit/gameplay/bell.hpp>

namespace {
using namespace circuit::test;
constexpr PlayerKey ringer{42, 15};
constexpr BlockPos target{8, 64, 8}, below{8, 63, 8}, over{8, 65, 8};
constexpr BlockPos north{8, 64, 7}, south{8, 64, 9}, east{9, 64, 8};
constexpr auto games = {"java-1.21.4", "java-1.21.8"};

struct Belfry : dispenser::Rack {
    explicit Belfry(const char* version, DimensionId dim = DimensionId::overworld, std::string_view rules = portal_rules)
        : Rack(version, dim, rules) {
        step({place({6, 63, 8}, blocks::stone()), PlayerPresence{ringer, {6.5, 64, 8.5}}, PlayerMode{ringer, 0}});
    }
    PlayerUse use(BlockPos p = target, Direction face = Direction::north) const {
        return {ringer, hotbar_first, p, face, Direction::east, Direction::east, false, true, 3, 3};
    }
    BlockState state(std::string_view name, std::vector<registry::Property> props = {}) const {
        const auto id = registry::find_block(bundle.schema.content_release, name).value();
        return BlockState::registered(props.empty() ? registry::block(id).default_state :
                                      registry::state_of(id, props).value());
    }
    BlockState bell_state(std::string facing = "north", std::string mount = "floor", bool powered = false) const {
        return state("bell", {{"attachment", mount}, {"facing", facing}, {"powered", powered ? "true" : "false"}});
    }
    BlockState at() const { return strict->block(level, target).value(); }
    auto sounds() const { return of_kind(strict->events(), TraceKind::bell_sound); }
    auto swings() const { return of_kind(strict->events(), TraceKind::bell_swing); }
};

CIRCUIT_TEST("bells use the mount axis and the measured upper edge for valid strikes") {
    for (auto game : games) {
        Belfry m(game);
        for (auto mount : {"floor", "ceiling", "single_wall", "double_wall"}) {
            const auto bell = m.bell_state("north", mount);
            for (auto d : all_directions) {
                const bool parallel = d == Direction::north || d == Direction::south;
                const auto a = std::string_view(mount);
                const bool allowed = is_horizontal(d) && (a == "ceiling" || parallel == (a == "floor"));
                require(bell::strikeable(bell, d, .8124f) == allowed &&
                        !bell::strikeable(bell, d, .812401f), "side and exact hit height");
            }
        }
        m.step({place(below, blocks::stone()), place(target, m.bell_state()), m.use(), m.use(),
                m.use(target, Direction::south), m.use(target, Direction::west)});
        const auto sounds = m.sounds(), swings = m.swings();
        require(sounds.size() == 3 && swings.size() == 2 && swings[0].a == 2 && swings[1].a == 3 &&
                sounds.back().key < swings[0].key, "only duplicate swings merge");
        auto other = m.use();
        other.slot = offhand_slot;
        auto sneaking = m.use();
        sneaking.sneaking = true;
        m.step({other, sneaking});
        require(m.sounds().size() == 1, "empty main hand while sneaking, no offhand strike");
    }
}

CIRCUIT_TEST("a wall bell changes support without changing its block entity and drops when both sides are lost") {
    for (auto game : games) {
        Belfry m(game);
        auto hang = m.use(north, Direction::south);
        hang.mount_bell_only = true;
        m.step({place(north, blocks::stone()), place(below, blocks::stone()),
                SetPlayerSlot{ringer, hotbar_first, {items::bell, 2}}, hang});
        const auto be = m.strict->block_entity(m.level, target).value();
        require(be && m.at() == m.bell_state("north", "single_wall") && m.sounds().size() == 1 &&
                m.sounds().front().a == 1 && m.strict->player(ringer)->slots[hotbar_first] == ItemStack{items::bell, 1},
                "wall placement and one debit");
        const auto cold = m.step({place(south, blocks::stone())});
        require(m.at() == m.bell_state("north", "double_wall"), "second wall");
        m.open(cold);
        m.step({place(north, blocks::air())});
        require(m.at() == m.bell_state("south", "single_wall") && m.strict->block_entity(m.level, target).value() == be,
                "the remaining wall becomes the anchor after a reload");
        m.step({place(south, blocks::air())});
        const auto born = of_kind(m.strict->events(), TraceKind::entity_spawned);
        require(m.at().is_air() && born.size() == 1 &&
                m.strict->appearance(m.level, {born.front().a})->item().stack == ItemStack{items::bell, 1},
                "support loss drops one bell with the floor still present");
    }
}

CIRCUIT_TEST("bells need a full base or center support above and power only on a rising edge") {
    for (auto game : games) {
        Belfry m(game);
        const auto fence = m.state("oak_fence");
        m.step({place(below, fence), SetPlayerSlot{ringer, hotbar_first, {items::bell, 1}},
                m.use(below, Direction::up)});
        require(m.at().is_air() && m.sounds().empty(), "a fence does not supply a whole top");
        m.step({place(over, fence), m.use(over, Direction::down)});
        require(m.at() == m.bell_state("east", "ceiling"), "hanging uses center support");
        const auto old = m.at();
        const auto saved = m.step({place(east, blocks::redstone_block())});
        require(m.at() == m.bell_state("east", "ceiling", true) && bell::rising(old, m.at()) &&
                m.sounds().size() == 1 && m.swings().size() == 1 && m.swings()[0].a == 5, "ring in facing direction");
        m.open(saved);
        m.step({place(north, blocks::redstone_block()), place(east, blocks::air())});
        require(m.sounds().empty() && bell::rising(old, m.at()), "steady power after reload");
        m.step({place(north, blocks::air())});
        require(m.at() == old && m.sounds().empty(), "falling edge is silent");
        m.step({place(north, blocks::redstone_block())});
        require(m.sounds().size() == 1, "powered again");
        m.step({place(target, blocks::air()), place(target, old)});
        require(m.sounds().empty() && m.at() == old, "no initial power sample");
        m.step({place(east, blocks::stone())});
        require(m.sounds().size() == 1 && bell::rising(old, m.at()), "neighbor notice samples power");
    }
}

CIRCUIT_TEST("projectile impacts obey bell axis and height and a missing bell cancels its queued action") {
    for (auto game : games) {
        for (int i = 0; i < 3; ++i) {
            Belfry m(game);
            SummonEntity shot{"minecraft:snowball", {8.5, i == 1 ? 64.85 : 64.5, 10.}, {0., 0., -2.}};
            shot.projectile.emplace().item = {items::snowball, 1};
            m.step({place(below, blocks::stone()), place(target, m.bell_state(i == 2 ? "east" : "north")), shot});
            auto n = m.sounds().size();
            m.step();
            n += m.sounds().size();
            require(n == (i == 0 ? 1u : 0u), "one audible central strike");
        }
        Belfry m(game);
        auto use = m.use();
        use.ring_bell_only = true;
        m.step({place(below, blocks::stone()), place(target, m.bell_state()), use, place(target, blocks::air()), use});
        require(m.sounds().size() == 1 && m.swings().empty(), "a stale strike fails and no action leaks");
        Belfry old(game, DimensionId::overworld, player_rules);
        old.step({place(below, blocks::stone()), place(target, old.bell_state()), old.use(),
                  place(east, blocks::redstone_block())});
        require(old.at() == old.bell_state() && old.sounds().empty(), "legacy passive bell");
    }
}
} // namespace
