// SPDX-License-Identifier: AGPL-3.0-only
#include "dispenser_fixture.hpp"
#include <bit>

namespace {
using namespace circuit::test;
constexpr BlockPos origin{8, 64, 8};
constexpr auto games = {"java-1.21.4", "java-1.21.8"};
constexpr auto surface = DimensionId::overworld;

struct Pool : dispenser::Rack {
    explicit Pool(const char* version, DimensionId host = surface, std::string_view rules = portal_rules)
        : Rack(version, host, rules) {}

    BlockState state(std::string_view name, std::vector<registry::Property> props = {}) const {
        const auto id = registry::find_block(bundle.schema.content_release, name).value();
        return BlockState::registered(props.empty() ? registry::block(id).default_state :
                                      registry::state_of(id, props).value());
    }
    BlockState at(BlockPos pos) const { return strict->block(level, pos).value(); }
    auto sounds() const { return of_kind(strict->events(), TraceKind::sponge_sound); }
};

CIRCUIT_TEST("sponge uptake follows connected cells up to six steps and rechecks a dry neighbor on reload") {
    for (auto game : games) for (const auto dim : level_order) {
        Pool m(game, dim);
        const auto dry = m.state("sponge"), wet = m.state("wet_sponge");
        const auto expected = dim == DimensionId::the_nether ? dry : wet;
        constexpr auto first = origin.relative(Direction::east);
        constexpr auto diagonal = first.relative(Direction::north);
        const auto resting = m.step({place(origin, dry), place(diagonal, blocks::water_source())});
        require(m.at(origin) == dry && m.sounds().empty(), "diagonal water alone is out of reach");
        const auto resume = [&] { return m.step({place(first, blocks::water_flowing(4))}); };
        const auto initial = m.admit;
        const auto once = resume();
        const auto cues = m.sounds();
        require(m.at(origin) == expected && m.at(diagonal).is_air() && m.at(first).is_air(),
                "flowing water connects the source");
        require(cues.size() == (dim == DimensionId::the_nether ? 2u : 1u) && !cues.back().a &&
                cues.back().pos == origin, "one neighbor pass");
        if (dim == DimensionId::the_nether) {
            const auto pitch = std::bit_cast<float>(static_cast<std::uint32_t>(cues[0].b));
            const auto effects = of_kind(m.strict->events(), TraceKind::level_event);
            require(cues[0].a == 1 && pitch >= .7f && pitch <= 1.2f * .7f && effects.size() == 1 &&
                    effects[0].pos == origin && effects[0].a == 2009, "drying precedes absorption");
        }
        m.open(resting);
        m.admit = initial;
        require(resume() == once && m.sounds() == cues, "the same position and step replay the same sound");
        Pool path(game, dim);
        std::vector<CommandBody> list;
        for (int i = 1; i <= 7; ++i) list.push_back(place(origin.relative(Direction::east, i), blocks::water_source()));
        list.push_back(place(origin, dry));
        path.step(list);
        require(path.at(origin) == expected && path.at(origin.relative(Direction::east, 6)).is_air() &&
                path.at(origin.relative(Direction::east, 7)) == blocks::water_source(), "path length is bounded");
    }
}

CIRCUIT_TEST("placing a sponge into deep water allows the first removal to start a second bounded pass") {
    for (auto game : games) for (bool neighbor : {true, false}) {
        Pool m(game);
        std::vector<CommandBody> list;
        std::vector<BlockPos> water;
        for (int x = -4; x <= 4; ++x) for (int y = -4; y <= 4; ++y) for (int z = -4; z <= 4; ++z) {
            if (neighbor && std::abs(x) <= 1 && std::abs(y) <= 1 && std::abs(z) <= 1) continue;
            water.push_back({origin.x + x, origin.y + y, origin.z + z});
            list.push_back(place(water.back(), blocks::water_source()));
        }
        list.push_back(place(origin, m.state("sponge")));
        if (neighbor) list.push_back(place(origin.relative(Direction::down), blocks::water_source()));
        m.step(std::move(list));
        require(m.at(origin) == m.state("wet_sponge") && m.sounds().size() == (neighbor ? 1u : 2u),
                "a pending neighbor loop cannot reenter");
        const auto remaining = std::ranges::count_if(water, [&](BlockPos pos) { return m.at(pos).is(BlockType::water); });
        require(remaining == (neighbor ? 639 : 616), "observed counts in the 9 by 9 by 9 water cube");
        if (!neighbor) require(m.at({8, 60, 8}).is_air() && m.at({8, 68, 8}).is_air() &&
                m.at({9, 67, 8}).is_air() && m.at({8, 66, 6}).is(BlockType::water), "frontier order");
    }
}

CIRCUIT_TEST("sponge drains a waterlogged inventory without spilling it and stops at waterlogged barriers") {
    constexpr auto a = origin.relative(Direction::east);
    constexpr auto b = a.relative(Direction::east);
    for (auto game : games) {
        Pool m(game);
        const auto chest = blocks::chest();
        m.step({place(a, chest.with_flag(true)), insert(a, 0, items::apple, 3), place(b, blocks::water_falling()),
                place(origin, m.state("sponge"))});
        require(m.at(a) == chest && m.at(b).is_air() && m.at(origin) == m.state("wet_sponge") &&
                m.strict->block_entity(surface, a).value().value().slots[0] == ItemStack{items::apple, 3},
                "chest remains in place and passes the search");
        m.step({place(b, blocks::water_source())});
        require(m.at(b) == blocks::water_source() && m.sounds().empty(), "a wet sponge never drains again");
        Pool n(game);
        const auto barrier = n.state("barrier", {{"waterlogged", "true"}});
        n.step({place(b, blocks::water_source()), place(a, barrier), place(origin, n.state("sponge"))});
        require(n.at(a) == barrier && n.at(b) == blocks::water_source() && n.at(origin) == n.state("sponge") &&
                n.sounds().empty(), "barriers are not drainable");
    }
}

CIRCUIT_TEST("sponge dries aquatic vegetation and respects earlier rules") {
    constexpr auto plant = origin.relative(Direction::east);
    for (auto game : games) {
        for (const auto* name : {"seagrass", "kelp"}) {
            Pool m(game);
            m.step({place(plant.relative(Direction::down), blocks::stone()), place(plant, m.state(name)),
                    place(origin, m.state("sponge"))});
            require(m.at(plant).is_air() && m.at(origin) == m.state("wet_sponge"), "water plant removed");
            const auto born = of_kind(m.strict->events(), TraceKind::entity_spawned);
            if (std::string_view(name) == "kelp")
                require(born.size() == 1 && m.strict->appearance(m.level, {born[0].a})->item().stack ==
                        ItemStack{items::kelp, 1}, "one kelp falls");
            else require(born.empty(), "seagrass does not drop");
        }
        Pool old(game, surface, player_rules);
        old.step({place(plant, blocks::water_source()), place(origin, old.state("sponge"))});
        require(old.at(origin) == old.state("sponge") && old.at(plant) == blocks::water_source() && old.sounds().empty(),
                "the earlier rules preserve passive states");
    }
}
} // namespace
