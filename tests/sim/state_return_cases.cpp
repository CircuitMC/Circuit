// SPDX-License-Identifier: AGPL-3.0-only
// Records that leave the world and come back, and records that are written
// back after something else changed in the same tick.
#include "saved_fixture.hpp"
#include "species_scene.hpp"
#include "../../src/gameplay/boat.hpp"
#include "../../src/gameplay/mount.hpp"
#include <circuit/gameplay/reward_loot.hpp>

namespace {
using namespace circuit::test;
using species::Scene;
using species::visitor;
namespace boats = circuit::gameplay::detail::boats;
namespace mounts = circuit::gameplay::detail::mounts;

const Entity& only(const WorldDump& state, EntityKind kind) {
    const auto& all = state.overworld().entities;
    require(std::ranges::count(all, kind, &Entity::kind) == 1, std::format("one {}", entity_kind_name(kind)));
    return *std::ranges::find(all, kind, &Entity::kind);
}

CIRCUIT_TEST("a sweep that kills the rider of a ravager or a horse leaves no link on the mount") {
    for (auto game : species::games) for (bool raid : {true, false}) {
        const auto carrier = raid ? EntityKind::ravager : EntityKind::skeleton_horse;
        const auto rider = raid ? EntityKind::vindicator : EntityKind::skeleton;
        Scene s(game);
        s.with_player();
        auto state = s.step({SetPlayerSlot{visitor, 36, {items::diamond_sword, 1}}});
        state.players.front().avatar->on_ground = true;
        const auto mount = species::put(state, carrier, {56.5, 64., 10.5}, 4411, true).id;
        const auto actor = species::put(state, rider, {56.5, 64., 10.5}, 4412, true).id;
        auto& pair = state.level(species::level).entities;
        auto& hull = *std::ranges::find(pair, mount, &Entity::id);
        auto& top = *std::ranges::find(pair, actor, &Entity::id);
        hull.mob().edit_equipped().jockey = actor;
        top.position = mounts::jockey_seat(hull);
        (raid ? top.mob().health : top.skeleton().health) = 1.f;
        const auto before = hull.mob().health;
        require(boats::valid_links(state), "a seated rider");
        s.open(state);
        state = s.step({PlayerAttackAnimal{visitor, actor, 30}});
        const auto& hit = only(state, carrier);
        require(hit.mob().health < before && hit.mob().health > 0.f, "the sweep wounds the mount");
        require((raid ? only(state, rider).mob().health : only(state, rider).skeleton().health) == 0.f, "the rider dies");
        require(!hit.jockey().value, "nobody sits on the mount");
        require(boats::valid_links(state), "links that a save accepts");
        s.save(state);
        for (int i = 0; i < 25; ++i) state = s.step();
        s.save(state);
        // The column leaves and comes back with the mount in it.
        s.step({RemoveTicket{11}, PlayerPresence{visitor, species::feet, false}});
        for (int i = 0; i < 3; ++i) s.step();
        s.step({ticket(12, {3, 0}, 1)});
        for (int i = 0; i < 3; ++i) state = s.step();
        require(!only(state, carrier).returns && !only(state, carrier).jockey().value, "the mount is back alone");
        s.save(state);
    }
}

CIRCUIT_TEST("a wounded villager remembers the neighbor that the same sweep killed") {
    for (auto game : species::games) {
        Scene s(game);
        s.with_player();
        auto state = s.step({SetPlayerSlot{visitor, 36, {items::diamond_sword, 1}}});
        state.players.front().avatar->on_ground = true;
        const auto victim = species::put(state, EntityKind::villager, {56.5, 64., 10.}, 4411, true).id;
        const auto witness = species::put(state, EntityKind::villager, {57.3, 64., 10.}, 4412, true).id;
        std::ranges::find(state.level(species::level).entities, victim, &Entity::id)->mob().health = 1.f;
        s.open(state);
        state = s.step({PlayerAttackAnimal{visitor, victim, 30}});
        const auto& seen = *std::ranges::find(state.overworld().entities, witness, &Entity::id);
        require(seen.mob().health > 0.f && seen.mob().health < 20.f, "the sweep wounds the neighbor");
        const auto& talk = seen.resident().gossips;
        const auto told = [&](GossipType type) {
            return std::ranges::any_of(talk, [&](const auto& g) { return g.target == visitor && g.type == type; });
        };
        require(told(GossipType::major_negative) && told(GossipType::minor_negative), "the kill and the own wound");
        s.save(state);
    }
}

CIRCUIT_TEST("a parrot hit before it perches leaves the shoulder with a valid attacker") {
    for (auto game : species::games) {
        Scene s(game);
        auto state = s.with_player();
        const bool modern = s.bundle.protocol == 772;
        auto& bird = species::put(state, EntityKind::parrot, species::feet);
        bird.tick_count = 400;
        bird.mob().player_credit = 95;
        auto& pet = wildlife::as<wildlife::Parrot>(bird.mob().edit_equipped().profile);
        pet.owner = visitor;
        pet.perch_delay = 0;
        require(bird.set_animal_attacker({{3, 9}, 395, 395, 0, true, true, false, !modern}), "a hit five ticks ago");
        s.open(state);
        state = s.step();
        require(state.players.front().shoulder_mask && state.overworld().entities.empty(), "the bird perches");
        s.save(state);
        state.players.front().shoulder_delay = 0;
        state.players.front().shoulder_release = true;
        s.open(state);
        state = s.step();
        const auto& back = only(state, EntityKind::parrot);
        require(!state.players.front().shoulder_mask && back.tick_count <= 1 && back.animal_attacker().player == modern,
                "a new clock, and the attacker as after a reload");
        s.save(state);
        for (int i = 0; i < 110; ++i) state = s.step();
        s.save(state);
    }
}

CIRCUIT_TEST("a bee keeps its name and its effects in the nest") {
    // Recorded on both official servers (probe creatures/bee_hive).
    const BlockPos nest{56, 64, 10};
    for (auto game : species::games) for (bool visible : {false, true}) {
        Scene s(game);
        const auto id = registry::find_block(s.bundle.schema.content_release, "bee_nest").value();
        auto state = s.step({place(nest, BlockState::registered(registry::block(id).default_state))});
        auto& bee = species::put(state, EntityKind::bee, {56.5, 64.4, 9.4});
        auto& traits = wildlife::as<wildlife::Bee>(bee.mob().edit_equipped().profile);
        traits.has_hive = traits.nectar = true;
        traits.hive = nest;
        const auto label = named(items::name_tag, 1, "Buzz", 0, s.bundle.protocol).components;
        require(bee.set_animal_name(label, visible), "a name");
        const effects::Effect regeneration{effects::id("regeneration").value(), {{1, 4000, false, false, false}}};
        require(bee.set_splash_effects({regeneration}), "an effect");
        s.open(state);
        for (int i = 0; i < 40 && !state.overworld().entities.empty(); ++i) state = s.step();
        require(state.overworld().entities.empty(), "the bee goes in");
        const auto& boxes = state.overworld().block_entities;
        require(boxes.size() == 1 && boxes.front().second.hive->bees.size() == 1, "and stays there");
        s.save(state);
        state.level(species::level).block_entities.front().second.hive.edit().bees.front().ticks = 5000;
        state.day_time = 6000;
        s.open(state);
        for (int i = 0; i < 3 && state.overworld().entities.empty(); ++i) state = s.step();
        const auto& out = only(state, EntityKind::bee);
        require(out.animal_name() == label && out.animal_name_visible() == visible, "the name comes out again");
        require(out.animal_effects().size() == 1 && out.animal_effects().front().id == regeneration.id &&
                out.animal_effects().front().levels.front().amplifier == 1 &&
                out.animal_effects().front().levels.front().duration > 3900 &&
                !out.animal_effects().front().levels.front().particles, "and so does the effect");
        s.save(state);
    }
}

CIRCUIT_TEST("a strict fill over a jukebox with a disc or a structure block of another mode can still be saved") {
    using namespace circuit::test::saved;
    Host h("java-1.21.8", DimensionId::overworld);
    auto songs = std::make_shared<GameData>();
    songs->jukebox_song = [](const ItemStack& item) -> std::optional<GameData::JukeboxSong> {
        if (item.item == items::music_disc_11) return GameData::JukeboxSong{0, 1, 11};
        return {};
    };
    h.options.data = std::move(songs);
    h.open(h.strict->dump());
    const auto empty = h.part("jukebox");
    const auto edit = [&](std::string_view mode) {
        const auto block = registry::find_block(h.bundle.schema.content_release, "structure_block").value();
        const std::array props{registry::Property{"mode", std::string(mode)}};
        return BlockState::registered(registry::state_of(block, props).value());
    };
    const auto before = h.step({place({1, 64, 0}, empty), place({2, 64, 0}, empty), place({5, 64, 0}, edit("load")),
                                PlayerPresence{user, {1.5, 64, 2.5}}, PlayerMode{user, 0},
                                SetPlayerSlot{user, 36, {items::music_disc_11, 1}},
                                PlayerUse{user, 36, {1, 64, 0}, Direction::south, Direction::north, Direction::north,
                                          false, true, 3, 3}});
    const auto full = state_at(before, {1, 64, 0});
    require(jukebox_record(full) == true, "a loaded jukebox");
    const auto run = [&](BlockPos first, BlockPos last, BlockState state, bool single) {
        h.open(before);
        FillBlocks fill{first, last, state.raw()};
        fill.single = single;
        fill.strict = true;
        StoredPlacement body{first, first, 0, false, {}, {}};
        body.return_only = true;
        body.operation = fill;
        const auto next = h.step({body});
        h.save(next);
        const auto result = of_kind(h.strict->events(), TraceKind::placement_result);
        require(result.size() <= 1, "one result");
        return next;
    };
    // The official server hides the disc behind the empty state and leaves
    // the mode of the record (probe commands/strict_blocks). The model has
    // neither, so a strict placement is refused like any other.
    for (const auto& next : {run({1, 64, 0}, {1, 64, 0}, empty, true), run({0, 64, 0}, {3, 64, 0}, empty, false),
                             run({2, 64, 0}, {2, 64, 0}, full, true)}) {
        require(next.overworld().blocks == before.overworld().blocks &&
                block_entity_at(next, {1, 64, 0})->slots == block_entity_at(before, {1, 64, 0})->slots, "nothing is placed");
    }
    require(state_at(run({5, 64, 0}, {5, 64, 0}, edit("save"), true), {5, 64, 0}) == edit("load"), "the mode stays");
    // What agrees is still placed, with its contents.
    const auto fresh = run({0, 64, 0}, {0, 64, 0}, empty, true);
    require(state_at(fresh, {0, 64, 0}) == empty, "a new jukebox");
    const auto stone = run({0, 64, 0}, {5, 64, 0}, blocks::stone(), false);
    require(state_at(stone, {1, 64, 0}) == blocks::stone() && stone.overworld().entities.empty(), "another block");
}

// Answers a check without a place, and nothing once it knows the place: a
// table with a function that Circuit cannot run in a real opening.
struct Fickle final : RewardTable {
    const std::string& sequence() const noexcept override { static const std::string name{"lab:fickle"}; return name; }
    SequenceIdHash sequence_hash() const noexcept override { return {}; }
    std::optional<std::vector<ItemStack>> roll(const GameData&, RewardRandom&, const RewardContext& where) const override {
        if (where.position) return {};
        return std::vector<ItemStack>{{items::rail, 6}};
    }
};

CIRCUIT_TEST("a sealed container whose table fails opens empty and the engine runs on") {
    // Both official servers empty a container of a table they cannot find
    // (probe commands/sealed_loot).
    using namespace circuit::test::saved;
    const BlockPos at{8, 65, 8};
    enum class How { opened, hopper, dispensed, broken, comparator, cart, minecart_broken };
    for (auto game : saved::games)
        for (auto how : {How::opened, How::hopper, How::dispensed, How::broken, How::comparator, How::cart, How::minecart_broken}) {
            Host h(game, DimensionId::overworld);
            auto data = std::make_shared<GameData>();
            data->reward_tables["lab:fickle"] = std::make_shared<Fickle>();
            h.options.data = data;
            h.open(h.strict->dump());
            const bool rolling = how == How::cart || how == How::minecart_broken;
            const auto box = how == How::dispensed ? blocks::dispenser(Direction::north) : blocks::chest();
            std::vector<CommandBody> field{PlayerPresence{user, {8.5, 65, 6.5}}, PlayerMode{user, 0}, SetGameRule{"doMobSpawning", 0}};
            if (!rolling) field.push_back(place(at, box));
            auto state = h.step(std::move(field));
            require(!h.refused(), "the scene is accepted");
            const DeferredLoot loot{DeferredLoot::Table::named, rolling ? 0 : 5, "lab:fickle"};
            if (rolling) {
                auto& e = state.level(h.level).entities.emplace_back(EntityKind::minecart);
                e.assign_spawn_id({state.next_entity_id++});
                e.uuid = {21, e.id.value};
                e.position = {8.5, 65., 8.5};
                CartData load;
                load.type = CartType::chest;
                load.slots.resize(27);
                load.loot = loot;
                e.vehicle_load() = CartRecord(std::move(load));
            } else {
                auto& boxes = state.level(h.level).block_entities;
                std::ranges::find(boxes, at, &std::pair<BlockPos, BlockEntity>::first)->second.loot = loot;
            }
            h.open(state);
            std::vector<CommandBody> act;
            if (how == How::opened) act.push_back(PlayerUse{user, 36, at, Direction::north, Direction::south, Direction::south, false, true, 8, 8});
            if (how == How::hopper || how == How::cart) act.push_back(place(at.relative(Direction::down), blocks::hopper()));
            if (how == How::dispensed) act.push_back(place(at.relative(Direction::west), blocks::redstone_block()));
            if (how == How::broken) act.push_back(PlayerBreak{user, at, true, 36});
            if (how == How::comparator) {
                act.push_back(place(at.relative(Direction::down).relative(Direction::east), blocks::stone()));
                act.push_back(place(at.relative(Direction::east), blocks::comparator(Direction::east)));
                act.push_back(place(at.relative(Direction::east).relative(Direction::south), blocks::stone()));
            }
            if (how == How::minecart_broken) act.push_back(RemoveEntity{state.overworld().entities.front().id});
            state = h.step(std::move(act));
            require(!h.refused(), "the opening is accepted");
            for (int i = 0; i < 12; ++i) state = h.step();
            const auto label = std::format("{} way {}", game, static_cast<int>(how));
            if (how == How::cart) require(!state.overworld().entities.front().vehicle_load()->loot, label + ": the cart is unsealed");
            else if (const auto* left = block_entity_at(state, at))
                require(!left->loot && std::ranges::all_of(left->slots, &ItemStack::empty), label + ": unsealed and empty");
            else require(how == How::broken || rolling, label + ": the container still stands");
            h.save(state);
        }
}
CIRCUIT_TEST("full chest carts can be removed, one or many at a time") {
    // Both official servers drop the whole load (probe commands/full_load).
    // The engine once refused whatever could need more than a hundred items.
    using namespace circuit::test::saved;
    enum class How { command, creative, sealed, train };
    for (auto game : saved::games) for (auto how : {How::command, How::creative, How::sealed, How::train}) {
        Host h(game, DimensionId::overworld);
        auto data = std::make_shared<GameData>();
        data->reward_tables["lab:fickle"] = std::make_shared<Fickle>();
        h.options.data = data;
        auto state = h.step({PlayerPresence{user, {8.5, 65, 6.5}}, PlayerMode{user, 1}, SetGameRule{"doMobSpawning", 0}});
        StoredPlacement kill{{8, 64, 8}, {8, 64, 8}, 0, false, {}, {}};
        kill.return_only = true;
        const int carts = how == How::train ? 5 : 1;
        for (int i = 0; i < carts; ++i) {
            auto& e = species::put(state, EntityKind::minecart, {8.5, 65., 8.5});
            kill.actors.push_back({e.id, e.uuid.high, e.uuid.low, h.level});
            CartData load;
            load.type = CartType::chest;
            load.slots.assign(27, how == How::sealed ? ItemStack{} : ItemStack{items::rail, 64});
            if (how == How::sealed) load.loot = {DeferredLoot::Table::named, 0, "lab:fickle"};
            e.vehicle_load() = CartRecord(std::move(load));
        }
        h.open(state);
        const auto target = state.overworld().entities.front().id;
        if (how == How::creative) state = h.step({PlayerCart{user, target, 0, true, 30}});
        else state = h.step({kill});
        require(!h.refused(), std::format("{} way {}: the removal is accepted", game, static_cast<int>(how)));
        unsigned rails = 0;
        for (const auto& e : state.overworld().entities) {
            if (e.kind == EntityKind::item && e.item().stack.item == items::rail) rails += static_cast<unsigned>(e.item().stack.count);
            require(e.kind != EntityKind::minecart, "no cart stays");
        }
        require(rails == (how == How::sealed ? 0u : 27u * 64u * static_cast<unsigned>(carts)), "the whole load falls out");
        h.save(state);
    }
}
} // namespace
