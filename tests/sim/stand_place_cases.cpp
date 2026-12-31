// SPDX-License-Identifier: AGPL-3.0-only
// Armor stands from their item, and TNT that remembers who lit it.
// minecraft.wiki "Armor Stand": eight orientations, no place without enough
// room for hands while dispensers ignore what is in the way, and the name of
// the item stays; "TNT": the entity keeps who lit it.
#include "dispenser_fixture.hpp"
#include <algorithm>
#include <array>
#include <format>

namespace {
using namespace circuit::test;
using circuit::entity::Uuid;
constexpr std::array games{"java-1.21.4", "java-1.21.8"};
constexpr PlayerKey user{41, 58};
constexpr PlayerPresence watching{user, {8.5, 64, 2.5}};
constexpr auto home = DimensionId::overworld;

struct Lawn : dispenser::Rack {
    explicit Lawn(std::string_view game) : Rack(game, home) {
        std::vector<CommandBody> field{SetDifficulty{2}, SetDayTime{6000}, SetGameRule{"randomTickSpeed", 0},
                                       SetGameRule{"doMobSpawning", 0}, watching, PlayerMode{user, 0}};
        for (int x = 1; x <= 14; ++x) for (int z = 1; z <= 14; ++z) field.push_back(place({x, 63, z}, blocks::stone()));
        ready = step(std::move(field));
    }
    BlockState part(std::string_view name) const {
        return BlockState::registered(registry::block(registry::find_block(bundle.schema.content_release, name).value()).default_state);
    }
    static PlayerInventory& mine(WorldDump& w) { return *std::ranges::find(w.players, user, &PlayerInventory::player); }
    static const PlayerInventory& mine(const WorldDump& w) { return *std::ranges::find(w.players, user, &PlayerInventory::player); }
    static std::vector<Entity> all(const WorldDump& w, EntityKind kind) {
        std::vector<Entity> out;
        std::ranges::copy_if(w.level(home).entities, std::back_inserter(out), [&](const Entity& e) { return e.kind == kind; });
        return out;
    }
    static PlayerUse click(BlockPos pos, Direction face = Direction::up, bool survival = true) {
        return {user, hotbar_first, pos, face, Direction::north, Direction::north, false, survival, 3, 3};
    }
    WorldDump with(ItemStack stack, float yaw = 0) {
        auto w = ready;
        mine(w).slots[hotbar_first] = std::move(stack);
        mine(w).avatar->yaw = yaw;
        return w;
    }
    WorldDump use(const WorldDump& from, PlayerUse what) {
        open(from);
        return step({watching, what});
    }
    WorldDump ready;
};

CIRCUIT_TEST("placing a floor frame counts once and an occupied face refuses a second frame") {
    for (auto game : games) {
        Lawn lawn(game);
        const auto place = Lawn::click({8, 63, 5});
        const auto first = lawn.use(lawn.with({items::item_frame, 2}), place);
        const auto again = lawn.step({place});
        for (const auto* state : {&first, &again}) {
            const auto& inv = Lawn::mine(*state);
            require(Lawn::all(*state, EntityKind::item_frame).size() == 1 &&
                    inv.slots[hotbar_first] == ItemStack{items::item_frame, 1} &&
                    inv.statistics.get(StatisticKind::used, "minecraft:item_frame") == 1,
                    "one frame, one item spent and one use");
        }
    }
}

CIRCUIT_TEST("an armor stand stands where its item is used and looks at the player") {
    constexpr std::array<std::array<float, 2>, 10> turns{{{0, 180}, {20, 180}, {30, -135}, {45, -135}, {90, -90},
                                                         {135, -45}, {180, 0}, {-160, 0}, {-90, 90}, {-45, 135}}};
    for (auto game : games) {
        Lawn lawn(game);
        for (const auto [yaw, expected] : turns) {
            const auto after = lawn.use(lawn.with({items::armor_stand, 3}, yaw), Lawn::click({8, 63, 8}));
            const auto stands = Lawn::all(after, EntityKind::armor_stand);
            require(stands.size() == 1, std::format("one stand on {}", game));
            const auto& body = stands[0];
            require(body.position == Vec3{8.5, 64, 8.5} && std::remainder(body.mob().yaw - expected, 360.f) == 0,
                    std::format("at {} {} {}, yaw {} for {}", body.position.x, body.position.y, body.position.z, body.mob().yaw, yaw));
            require(Lawn::mine(after).slots[hotbar_first] == ItemStack{items::armor_stand, 2}, "one item is spent");
            require(Lawn::mine(after).statistics.get(StatisticKind::used, "minecraft:armor_stand") == 1, "the use counts");
            const auto& trace = lawn.strict->trace();
            const auto cue = std::ranges::find(trace, TraceKind::stand_struck, &TraceRecord::kind);
            require(cue != trace.end() && cue->a == body.id.value && cue->b == 4 && cue[1].kind == TraceKind::stand_position,
                    "the sound of the place");
        }
        auto creative = lawn.with({items::armor_stand, 1});
        Lawn::mine(creative).avatar->game_mode = 1;
        const auto kept = lawn.use(creative, Lawn::click({8, 63, 8}, Direction::up, false));
        require(Lawn::all(kept, EntityKind::armor_stand).size() == 1 &&
                Lawn::mine(kept).slots[hotbar_first] == ItemStack{items::armor_stand, 1}, "creative keeps the item");
    }
}

CIRCUIT_TEST("an armor stand needs room for its whole body") {
    for (auto game : games) {
        Lawn lawn(game);
        const auto none = [&](const WorldDump& from, std::string_view why) {
            const auto after = lawn.use(from, Lawn::click({8, 63, 8}));
            const auto held = Lawn::mine(after).slots[hotbar_first];
            require(Lawn::all(after, EntityKind::armor_stand).size() == Lawn::all(from, EntityKind::armor_stand).size() &&
                    held == ItemStack{items::armor_stand, 2},
                    std::format("{} on {}: {} stands, {} left", why, game, Lawn::all(after, EntityKind::armor_stand).size(), held.count));
        };
        const auto hand = lawn.with({items::armor_stand, 2});
        lawn.open(hand);
        none(lawn.step({watching, place({8, 65, 8}, blocks::stone())}), "a block at its head");
        lawn.open(hand);
        SpawnGroundMob other{.species = GroundSpecies::armor_stand, .equipment = EquipmentProfile::initial(GroundSpecies::armor_stand)};
        other.position = {8.9, 64, 8.5};
        other.health = other.equipment->maximum(other.species);
        none(lawn.step({watching, other}), "another stand in the way");
        const auto after = lawn.use(hand, Lawn::click({8, 63, 2}));
        require(Lawn::all(after, EntityKind::armor_stand).empty(), "the player in the way");
    }
}

CIRCUIT_TEST("a dispenser puts an armor stand in front of itself even into a block") {
    for (auto game : games) for (const bool walled : {false, true})
        for (const auto& [facing, yaw] : std::array<std::pair<Direction, float>, 4>{{{Direction::south, 0.f}, {Direction::west, 90.f},
                                                                                  {Direction::north, 180.f}, {Direction::east, -90.f}}}) {
        Lawn lawn(game);
        const BlockPos box{7, 64, 9}, front = box.relative(facing);
        lawn.open(lawn.ready);
        std::vector<CommandBody> setup{watching, place(box, blocks::dispenser(facing)), InsertItem{box, 0, {items::armor_stand, 2}}};
        if (walled) setup.push_back(place(front, blocks::stone()));
        lawn.step(std::move(setup));
        auto now = lawn.step({watching, place(box.relative(Direction::up), blocks::redstone_block())});
        for (int i = 0; i < 6 && Lawn::all(now, EntityKind::armor_stand).empty(); ++i) now = lawn.step({watching});
        const auto stands = Lawn::all(now, EntityKind::armor_stand);
        require(stands.size() == 1 && stands[0].position == Vec3{front.x + .5, 64, front.z + .5} &&
                std::remainder(stands[0].mob().yaw - yaw, 360.f) == 0, "in the middle of the cell, looking away");
        const auto& boxes = now.level(home).block_entities;
        const auto station = std::ranges::find_if(boxes, [&](const auto& be) { return be.first == box; });
        require(station != boxes.end() && station->second.slots.at(0) == ItemStack{items::armor_stand, 1}, "one item is spent");
    }
}

CIRCUIT_TEST("the player who lights TNT answers for its kills") {
    const auto flint = items::flint_and_steel;
    for (auto game : games) for (const bool by_hand : {true, false}) {
        Lawn lawn(game);
        const BlockPos charge{8, 64, 8};
        lawn.open(lawn.with({flint, 1}));
        const auto placed = lawn.step({watching, place(charge, lawn.part("tnt"))});
        auto now = by_hand ? lawn.use(placed, Lawn::click(charge)) :
                             lawn.step({watching, place(charge.relative(Direction::east), blocks::redstone_block())});
        const auto lit = Lawn::all(now, EntityKind::primed_tnt);
        require(lit.size() == 1 && lit[0].tnt().lit_by == (by_hand ? Uuid{user.hi, user.lo} : Uuid{}), "who lit it");
        // A restart in the middle keeps it.
        lawn.open(now);
        now = lawn.step({watching, SpawnAnimal{.species = AnimalSpecies::pig, .position = {8.5, 64, 10.5}}});
        require(Lawn::all(now, EntityKind::pig).size() == 1, "a pig beside it");
        bool named = false;
        for (int i = 0; i < 85 && !Lawn::all(now, EntityKind::primed_tnt).empty(); ++i) {
            now = lawn.step({watching});
            named |= std::ranges::contains(lawn.strict->trace(), TraceKind::player_cart_blast_source, &TraceRecord::kind);
        }
        const auto& score = Lawn::mine(now).statistics;
        require(score.get(StatisticKind::killed, "minecraft:pig") == by_hand &&
                score.get(StatisticKind::custom, "minecraft:mob_kills") == by_hand,
                std::format("credit on {}: {}", game, score.get(StatisticKind::killed, "minecraft:pig")));
        require(named == by_hand, "the wound names the player");
    }
}

CIRCUIT_TEST("a burning arrow lights TNT in the name of its shooter") {
    for (auto game : games) for (const bool mob : {false, true}) {
        Lawn lawn(game);
        const BlockPos charge{8, 64, 8};
        lawn.open(lawn.ready);
        std::vector<CommandBody> setup{watching, place(charge, lawn.part("tnt"))};
        if (mob) setup.push_back(SpawnGroundMob{.species = GroundSpecies::armor_stand, .position = {3.5, 64, 12.5}, .health = 20,
                                                .equipment = EquipmentProfile::initial(GroundSpecies::armor_stand)});
        auto now = lawn.step(std::move(setup));
        // Any living identity will do for the shooter of a mob's arrow.
        const Uuid by = mob ? Lawn::all(now, EntityKind::armor_stand).at(0).uuid : Uuid{user.hi, user.lo};
        auto& arrow = now.level(home).entities.emplace_back(EntityKind::arrow);
        arrow.assign_spawn_id({now.next_entity_id++});
        arrow.uuid = {23, arrow.id.value};
        arrow.last_tick = now.time;
        arrow.position = {8.5, 64.5, 6.5};
        arrow.velocity = {0, 0, 1.5};
        arrow.arrow().fire = 100;
        auto& shot = arrow.arrow().shot.emplace();
        shot.weapon = {items::bow, 1};
        shot.has_origin = true;
        shot.pickup_disabled = mob;
        if (mob) shot.set_mob_owner(by);
        else shot.owner = user;
        lawn.open(now);
        for (int i = 0; i < 6 && Lawn::all(now, EntityKind::primed_tnt).empty(); ++i) now = lawn.step({watching});
        const auto lit = Lawn::all(now, EntityKind::primed_tnt);
        require(lit.size() == 1 && lit[0].tnt().lit_by == by, std::format("lit by its shooter on {}", game));
    }
}
} // namespace
