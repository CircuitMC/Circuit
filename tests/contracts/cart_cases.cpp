// SPDX-License-Identifier: AGPL-3.0-only
#include "../support/check.hpp"
#include <circuit/contracts/cart_event.hpp>
#include <circuit/contracts/replay.hpp>
#include <circuit/contracts/version.hpp>

namespace {
using namespace circuit::contracts;
using circuit::test::require;
constexpr PlayerKey operator_key{8, 21};
constexpr EntityId vehicle{0x1000000000ffULL};

void check_cart_record(CommandBody body, unsigned tag) {
    const TickInput tick{1, {{1, body}}};
    const auto encoded = encode_tick_input(tick);
    require(encoded.at(20) == std::byte(tag) && decode_tick_input(encoded) == tick, "mobile record tag and fields");
    require(!decode_tick_input(std::span{encoded}.first(encoded.size() - 1)), "truncated mobile record");
    const bool modern = tag >= 151;
    require(decode_tick_input(encoded, {}, true, true, true, false).has_value() != modern, "old input gate");
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        const auto& bundle = **BundleRegistry::select_for_replay(game, portal_rules);
        const ReplayLog log{game, std::string(portal_rules), 17, {tick}, std::string(bundle.rules->block_registry)};
        require(decode_replay(encode_replay(log).value()) == log, "mobile menu replay");
        if (modern) require(!supports_extension(tick.commands.front(), player_rules, game), "cannot downgrade cart action");
    }
}

CIRCUIT_TEST("sealed cart and boat summons retain explicit table seeds through extended records") {
    for (int n = 0; n != 3; ++n) {
        const bool boat = n == 2;
        SummonEntity e{boat ? "minecraft:oak_chest_boat" : n ? "minecraft:hopper_minecart" :
                       "minecraft:chest_minecart", {3., 65., 2.}, {}};
        auto& slots = boat ? e.boat.emplace().slots : e.cart.emplace().slots;
        slots.resize(n == 1 ? 5 : 27);
        auto& loot = boat ? e.boat->loot : e.cart->loot;
        loot = VehicleLoot{"minecraft:chests/abandoned_mineshaft", -4723};
        CommandQueue q;
        require(q.admit(e, DimensionId::overworld) == 1, "sealed cargo admitted");
        const TickInput tick{2, q.drain()};
        auto bytes = encode_tick_input(tick);
        require(bytes.at(20) == std::byte{255} && bytes.at(21) == (boat ? std::byte{44} : std::byte{43}) &&
                bytes.at(22) == std::byte{1} && decode_tick_input(bytes) == tick, "vehicle loot replay");
        for (std::size_t end = 0; end != bytes.size(); ++end)
            require(!decode_tick_input(std::span(bytes).first(end)), "truncated vehicle table");
        bytes[21] = boat ? std::byte{43} : std::byte{44};
        require(!decode_tick_input(bytes), "wrong vessel type");
        for (auto game : {"java-1.21.4", "java-1.21.8"})
            require(!supports_extension(tick.commands.front(), player_rules, game), "no vehicle loot downgrade");
        slots.front() = {1, 1};
        require(!q.admit(e, DimensionId::overworld), "seed and cargo are exclusive");
        slots.front() = {};
        loot->seed = 0;
        require(q.admit(e, DimensionId::overworld).has_value(), "missing seed uses a world sequence");
        const TickInput unseeded{3, q.drain()};
        require(decode_tick_input(encode_tick_input(unseeded)) == unseeded, "zero seed replay");
    }
}

CIRCUIT_TEST("cart requests retain full entity numbers and keep historical container encodings distinct") {
    check_cart_record(PlayerCart{operator_key, vehicle, 1}, 151);
    check_cart_record(PlayerCart{operator_key, vehicle, 0, true, 32}, 151);
    PlayerUse use{operator_key, hotbar_first, {1, 12, 0}, Direction::up, Direction::north, Direction::north,
                  false, true, 3, 0};
    use.cart_only = true;
    check_cart_record(use, 152);
    use.flower_pot_only = true;
    require(!valid_player_extension(use, DimensionId::overworld), "only one placement intent");
    ContainerClick click{operator_key, {}, 4, 1, 0, false, {}, {}, -1, vehicle};
    check_cart_record(click, 153);
    click.bundle_index = 13;
    check_cart_record(click, 153);
    click.container = BlockPos{};
    require(!valid_player_extension(click, DimensionId::overworld), "fixed and mobile origins conflict");
    CloseContainer close{operator_key, {}, {}, false};
    check_cart_record(close, 14);
    close.drop = true;
    check_cart_record(close, 28);
    close.container = BlockPos{};
    check_cart_record(close, 35);
    close.cart = vehicle;
    require(!valid_player_extension(close, DimensionId::overworld), "no drop or fixed block on a cart close");
    close.drop = false;
    close.container.reset();
    check_cart_record(close, 155);
}

CIRCUIT_TEST("explicit spawner, chest and hopper cart data cannot alias ordinary summons") {
    SummonEntity spawn{"minecraft:minecart", {1, 65.0625, .5}, {}};
    check_cart_record(spawn, 23);
    auto& data = spawn.cart.emplace();
    spawn.type = "minecraft:spawner_minecart";
    data.cage.emplace();
    check_cart_record(spawn, 154);
    data.cage.emplace(AnimalSpecies::pig, 41, 80, 200, 3, 6, 16, 3);
    check_cart_record(spawn, 154);
    spawn.type = "minecraft:chest_minecart";
    require(!data.valid(spawn.type), "a spawner cannot masquerade as a chest");
    data.cage.reset();
    data.slots.resize(27);
    data.slots.back() = {1, 43};
    check_cart_record(spawn, 154);
    data.disabled = true;
    require(!data.valid(spawn.type), "only hoppers accept Enabled");
    spawn.type = "minecraft:hopper_minecart";
    require(!data.valid(spawn.type), "no hidden hopper slots");
    data.slots.resize(5);
    check_cart_record(spawn, 154);
}
CIRCUIT_TEST("cart device records preserve signed fuel, long fuses and exclusive hand intent") {
    SummonEntity spawn{"minecraft:furnace_minecart", {1, 65.0625, .5}, {}};
    auto& data = spawn.cart.emplace();
    data.device = FurnaceCart{-10, -0.75, 1.5};
    check_cart_record(spawn, 164);
    auto& drive = std::get<FurnaceCart>(data.device);
    drive.fuel = 32000;
    check_cart_record(spawn, 164);
    drive.burning = true;
    require(!data.valid(spawn.type), "the hot flag belongs to the ticking entity");
    drive.burning = false;
    drive.push_y = -0.;
    require(!data.valid(spawn.type), "reject a noncanonical omitted vertical push");
    data.device = ExplosiveCart{65536, 2.25f, 0.f};
    require(!data.valid(spawn.type), "furnace cannot carry a fuse");
    spawn.type = "minecraft:tnt_minecart";
    check_cart_record(spawn, 164);
    data.device = ExplosiveCart{-2, 0.f, 128.f};
    check_cart_record(spawn, 164);
    data.slots.resize(1);
    require(!data.valid(spawn.type), "no disguised cargo");
    data.slots.clear();
    data.device = ExplosiveCart{80, 128.25f, 1.f};
    require(!data.valid(spawn.type), "power bounds also apply on replay");

    PlayerUse use{operator_key, hotbar_first, {1, 12, 0}, Direction::up, Direction::north, Direction::north,
                  false, true, 3, 0};
    use.cart_only = true;
    for (auto item : {CartItem::furnace, CartItem::tnt}) {
        use.cart_item = item;
        check_cart_record(use, 165);
    }
    use.cart_item = CartItem{4};
    require(!valid_player_extension(use, DimensionId::overworld), "unknown vehicle extension");
    use.cart_item = CartItem::tnt;
    use.cart_only = false;
    require(!valid_player_extension(use, DimensionId::overworld), "device requires rail placement");
    check_cart_record(PlayerCart{operator_key, vehicle, 0, false, 0, true}, 166);
    check_cart_record(PlayerCart{operator_key, vehicle, 1, false, 0, true}, 166);
    require(!valid_player_extension(PlayerCart{operator_key, vehicle, 0, true, 10, true},
                                    DimensionId::overworld), "striking and fueling are separate actions");
}

CIRCUIT_TEST("cart blast causes and priming cues reject malformed or detached payloads") {
    TraceRecord e{};
    e.key.phase = Phase::entities;
    e.kind = TraceKind::cart_primed;
    e.a = vehicle.value;
    e.pos = {-1, 0, 0};
    e.b = std::uint64_t{0xfffffffc} << 32;
    e.c = std::bit_cast<std::uint32_t>(1.f);
    require(cart_event::priming(e) == Vec3{-.5, 0, 0}, "cue is quantized toward zero");
    e.c = 0;
    require(!cart_event::priming(e), "pitch is fixed");
    e.kind = TraceKind::cart_blast_source;
    e.b = 0;
    require(cart_event::victim(e), "timed blast has no owner");
    e.b = e.a;
    require(!cart_event::victim(e), "cart cannot be its own firing actor");
    e.kind = TraceKind::player_cart_blast_source;
    e.b = 0;
    require(!cart_event::victim(e), "player attribution requires a key");
    e.kind = TraceKind::cart_blast_source;
    e.b = std::bit_cast<std::uint32_t>(4.f);
    e.c = 1;
    auto blast = e;
    blast.kind = TraceKind::explosion;
    ++blast.key.seq;
    require(cart_event::detonation(e, blast), "power and event are adjacent");
    ++blast.key.seq;
    require(!cart_event::detonation(e, blast), "a detached explosion cannot consume a source");
    --blast.key.seq;
    e.b |= 1ULL << 32;
    require(!cart_event::detonation(e, blast), "power has no upper word");
}
} // namespace
