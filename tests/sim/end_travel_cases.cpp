// SPDX-License-Identifier: AGPL-3.0-only
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include "../../src/gameplay/portal_item.hpp"
#include "../../src/gameplay/item_travel.hpp"
#include <circuit/gameplay/item_ids.hpp>
#include <circuit/runtime/strict.hpp>
#include <cmath>

namespace {
using namespace circuit::test;
namespace rt = circuit::runtime;
constexpr auto surface = DimensionId::overworld;
constexpr auto destination = DimensionId::the_end;
constexpr BlockPos gate{0, 64, 0};

struct Transit {
    const VersionBundle& bundle;
    std::unique_ptr<rt::Engine> strict, oracle;
    Admissions admit;
    rt::EngineOptions config{};

    explicit Transit(std::string_view game, std::string_view rules = portal_rules)
        : bundle(**BundleRegistry::select_for_replay(game, rules)) {
        WorldDump start;
        start.entity_namespace = circuit::entity::Uuid{179, 77};
        start.next_entity_id = 1;
        open(start);
    }
    void open(const WorldDump& state) {
        strict = rt::strict_engine_factory()(bundle, 41, config, &state);
        oracle = circuit::oracle::oracle_engine_factory()(bundle, 41, config, &state);
        require(strict->dump() == oracle->dump(), "same initial owners");
    }
    WorldDump advance(const std::vector<Command>& input) {
        strict->advance(input);
        oracle->advance(input);
        const auto state = strict->dump();
        require(state == oracle->dump() && digest(state) == digest(oracle->dump()), "matching arrivals and timers");
        require(strict->trace() == oracle->trace() && strict->events() == oracle->events(), "matching ordered effects");
        require(strict->changes() == oracle->changes() && strict->persistence() == oracle->persistence(),
                "matching ownership and storage changes");
        require(strict->light_candidates() == oracle->light_candidates(), "matching landing light changes");
        return state;
    }
    WorldDump enter() {
        advance(admit({ticket(2, {}, 1), SetGameRule{"doTileDrops", 0}}));
        const auto portal = registry_block("end_portal");
        return advance(admit({place(gate, portal), SpawnItem{{0.5, 64.5, 0.5}, {}, {items::coal, 2}, 17, 84}}));
    }
};

const Entity& only(const WorldDump& state, DimensionId where) {
    const auto& items = state.level(where).entities;
    require(items.size() == 1 && items.front().kind == EntityKind::item, "one dropped item in its expected level");
    return items.front();
}

CIRCUIT_TEST("the two End portal item paths differ for a diagonal crossing and share the axial threshold") {
    using namespace circuit::gameplay::detail;
    const auto a = ItemPath::straight, b = ItemPath::separate_axes;
    const Vec3 from{-0.5, 64.5, -0.5}, to{1.5, 64.5, 1.5};
    require(touches_end_portal(gate, from, to, a) && !touches_end_portal(gate, from, to, b),
            "only the unsplit segment crosses the portal");
    for (auto path : {a, b}) {
        const Vec3 low{0.5, 64.125, 0.5}, high{0.5, 64.75, 0.5};
        require(touches_end_portal(gate, low, low, path) && !touches_end_portal(gate, high, high, path),
                "include only the low vertical face");
        const Vec3 start{0.5, 64.5, 0.5};
        constexpr double miss = 0.9999899863695413;
        const auto moved = [&](double d) { return touches_end_portal(gate, start, {0.5 - d, 64.5, 0.5}, path); };
        require(!moved(miss) && moved(std::nextafter(miss, 1.0)), "neighbouring inputs straddle intermediate-cell sampling");
    }
}

CIRCUIT_TEST("End entry survives removal of the portal and creates a platform across two columns") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Transit trial(game);
        const auto entered = trial.enter();
        const auto& source = only(entered, surface);
        require(source.item().portal.pending && !source.item().portal.cooldown && entered.level(destination).entities.empty(),
                "contact is not an immediate level change");
        const auto remove = trial.admit({place(gate, blocks::air())});
        const auto exit = trial.advance(remove);
        const auto& e = only(exit, destination);
        require(exit.overworld().entities.empty() && e.id == source.id && e.uuid == source.uuid &&
                e.item().stack == source.item().stack && entered.next_entity_id == exit.next_entity_id,
                "change the owner without a new birth");
        require(trial.strict->entity_occupied(e.uuid) && trial.oracle->entity_occupied(e.uuid), "one reserved identity");
        require(e.item().portal == ItemPortalState{false, 299} && e.item().age == 86 && e.item().pickup_delay == 15 &&
                e.last_tick == exit.time && e.tick_count == 2, "one motion and countdown per eligible turn");
        require(e.item().rotation.yaw == 90.f && e.position.x == 100.5 && e.position.z == 0.5 &&
                std::abs(e.position.y - 49.9208) < 1.e-12, "motion continues from the landing point");
        require(exit.level(destination).blocks.size() == 25, "five by five landing in an empty End");
        for (int x = 98; x <= 102; ++x)
            for (int z = -2; z <= 2; ++z)
                require(state_at(exit, {x, 48, z}, destination) == blocks::obsidian(), "platform cell");
        require(std::ranges::count_if(exit.tickets, [](const Ticket& t) {
            return t.type == TicketType::portal && t.dimension == destination && t.id != 2;
        }) == 1, "arrival does not overwrite the existing ticket");
        trial.open(entered);
        require(trial.advance(remove) == exit, "a running checkpoint preserves the pending visit");
        trial.open(exit);
        const auto after = trial.advance({});
        require(only(after, destination).item().portal == ItemPortalState{false, 298}, "resume cooldown in the End");
    }
}

CIRCUIT_TEST("item cooldown expires before portal contact and older player histories never opt in") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Transit legacy(game, player_rules);
        const auto ordinary = legacy.enter();
        require(!only(ordinary, surface).has_item_portal_state(), "old histories have no contact field");
        const auto clock = legacy.advance({});
        require(clock.level(destination).entities.empty() && only(clock, surface).item().age == 86, "unchanged old world");
        Transit trial(game);
        for (int cooldown : {1, 4}) {
            auto revised = ordinary;
            auto& item = revised.level(surface).entities.front();
            item.item().portal = {false, cooldown};
            trial.open(revised);
            const auto current = trial.advance({});
            const auto& observed = only(current, surface);
            const auto& portal = observed.item().portal;
            require(portal.pending == (cooldown == 1) && portal.cooldown == (cooldown == 1 ? 0 : 300) &&
                    !portal.returning && !portal.nether_entry, "positive cooldown blocks the crossing and refreshes");
        }
    }
}

CIRCUIT_TEST("multiple portal arrivals retain their UUIDs, payloads and one expiring destination ticket") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Transit trial(game);
        trial.advance(trial.admit({ticket(8, {}, 0)}));
        const auto source = trial.advance(trial.admit({place(gate, registry_block("end_portal")),
            SpawnItem{{0.3, 64.5, 0.5}, {}, {items::coal, 2}}, SpawnItem{{0.7, 64.5, 0.5}, {}, {items::wheat, 3}}}));
        const auto dest = trial.advance({});
        const auto& before = source.overworld().entities;
        const auto& after = dest.level(destination).entities;
        require(before.size() == 2 && after.size() == 2 && dest.overworld().entities.empty(), "both items arrive once");
        for (std::size_t i = 0; i < before.size(); ++i)
            require(before[i].uuid == after[i].uuid && before[i].item().stack == after[i].item().stack &&
                    after[i].item().portal.cooldown == 299, "preserve each identity through the batch");
        require(std::ranges::count_if(dest.tickets, [](const Ticket& t) { return t.type == TicketType::portal; }) == 1,
                "the portal owns only one ticket for the wave");
    }
}

CIRCUIT_TEST("End arrivals round the angle after converting a dropped item's heading to radians") {
    // Position and motion after a second tick in the two observed
    // versions. These adjacent table cells distinguish early rounding.
    struct Sample { float yaw; double x, z, vx, vz; };
    constexpr Sample samples[]{
        {-124.8980712890625f, 100.5396980180122, 0.22897358128437872, 0.038904058409138395, -0.26560589551072755},
        {-112.6153564453125f, 100.48113233648772, 0.22673224416492666, -0.018490310601908238, -0.26780240593054067},
        {-80.0189208984375f, 100.3368899040961, 0.27994011458121015, -0.15984789709689978, -0.21565869190772327},
        {-175.f, 100.73338044099246, 0.356595583300237, 0.22871283662399536, -0.14053633110098993}
    };
    for (const auto& sample : samples) {
        Entity item(EntityKind::item);
        item.item().rotation = {sample.yaw, 14.f};
        item.velocity = {0.125 * 0.98f, 0., 0.25 * 0.98f};
        circuit::gameplay::detail::end_arrival(item);
        const auto p = item.position, v = item.velocity;
        require(p.x + v.x == sample.x && p.z + v.z == sample.z &&
                v.x * 0.98f == sample.vx && v.z * 0.98f == sample.vz,
                "landing velocity from the observed first-step motion");
        require(item.item().rotation == ItemRotation{90.f, 14.f}, "retain pitch and reset yaw");
    }
}

CIRCUIT_TEST("End returns activate a cold spawn only once and do not advance the item in the overworld twice") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Transit trial(game);
        const auto to_end = [](auto) { return destination; };
        const auto start = trial.strict->dump();
        trial.config.overworld_floor_y = -61;
        trial.config.overworld_spawn = {9, 91, 8};
        trial.open(start);
        trial.advance(trial.admit({ticket(2, {}, 1)}, to_end));
        const SpawnItem item{{0.5, 64.5, 0.5}, {0.25, 0.03125, -0.125}, {items::coal, 2}, 17, 84, true, true};
        auto pending = trial.advance(trial.admit({place(gate, registry_block("end_portal")), item}, to_end));
        (void)only(pending, destination);
        auto& before = pending.level(destination).entities.front();
        require(before.item().portal == ItemPortalState{false, 0, true} && pending.overworld().chunks.empty(),
                "a return waits for the next eligible item turn without touching the destination");
        before.item().rotation = {-70.25f, -16.f};
        trial.open(pending);
        const auto remove = trial.admit({place(gate, blocks::air())}, to_end);
        const auto landed = trial.advance(remove);
        const auto& after = only(landed, surface);
        require(landed.level(destination).entities.empty() && after.id == before.id && after.uuid == before.uuid &&
                after.position == Vec3{9.5, -60., 8.5} && after.velocity == before.velocity &&
                after.item().rotation == before.item().rotation && after.item().age == 85 &&
                after.item().pickup_delay == 16 && after.item().portal == ItemPortalState{false, 300} &&
                after.tick_count == before.tick_count, "the earlier level cannot tick an arrival in this turn");
        require(std::ranges::is_sorted(trial.strict->trace(), {}, &TraceRecord::key),
                "a transfer belongs to the originating entity turn even when it activates other columns");
        trial.open(pending);
        require(trial.advance(remove) == landed, "return and ticket identity survive recovery after portal removal");
        trial.open(landed);
        const auto next = trial.advance({});
        const auto& moved = only(next, surface);
        require(moved.item().portal == ItemPortalState{false, 299} && moved.item().age == 86 &&
                moved.item().pickup_delay == 15 && moved.position == Vec3{9.745000004768372, -59.969375, 8.377499997615814},
                "movement resumes on the following turn without an entry rotation");
    }
}

CIRCUIT_TEST("End returns use the updated spawn surface and share one destination ticket for a batch") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Transit trial(game);
        const auto to_end = [](auto) { return destination; };
        auto tickets = trial.admit({ticket(2, {}, 1)});
        auto source = trial.admit({ticket(3, {}, 1)}, to_end);
        tickets.insert(tickets.end(), source.begin(), source.end());
        trial.advance(tickets);
        const auto pending = trial.advance(trial.admit({place(gate, registry_block("end_portal")),
            SpawnItem{{0.5, 64.5, 0.5}, {}, {items::coal, 2}, 17, 84},
            SpawnItem{{0.5, 64.5, 0.5}, {}, {items::iron_ingot, 1}, 17, 84}}, to_end));
        require(pending.level(destination).entities.size() == 2, "separate stacks touch the same portal");
        const auto landed = trial.advance(trial.admit({place({0, 33, 0}, blocks::glass())}));
        require(landed.level(destination).entities.empty() && landed.overworld().entities.size() == 2 &&
                std::ranges::count_if(landed.tickets, [](const Ticket& t) {
                    return t.dimension == surface && t.type == TicketType::portal;
                }) == 1, "exactly one new ticket is needed for simultaneous returns");
        for (std::size_t i = 0; i < 2; ++i) {
            const auto& a = pending.level(destination).entities[i];
            const auto& b = landed.overworld().entities[i];
            require(b.uuid == a.uuid && b.id == a.id && b.item().stack == a.item().stack &&
                    b.position == Vec3{0.5, 34., 0.5} && b.velocity == a.velocity &&
                    b.item().portal == ItemPortalState{false, 300}, "activation sees the change already made this tick");
        }
    }
}

CIRCUIT_TEST("End returns keep the old contact direction distinct and refresh cooldown under repeated contact") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Transit trial(game);
        const auto to_end = [](auto) { return destination; };
        trial.advance(trial.admit({ticket(2, {}, 1)}, to_end));
        auto state = trial.advance(trial.admit({place(gate, registry_block("end_portal")),
            SpawnItem{{0.5, 64.5, 0.5}, {}, {items::coal, 2}, 17, 84, true, true}}, to_end));
        (void)only(state, destination);
        auto& item = state.level(destination).entities.front();
        item.item().portal = {false, 2};
        trial.open(state);
        for (int n = 0; n < 3; ++n) {
            const auto held = trial.advance({});
            require(only(held, destination).item().portal == ItemPortalState{false, 300},
                    "an overlapping item in cooldown cannot return");
        }
        item.item().portal = {true, 0};
        for (const auto& make : {rt::strict_engine_factory(), circuit::oracle::oracle_engine_factory()}) {
            bool refused = false;
            try { (void)make(trial.bundle, 41, {}, &state); }
            catch (const std::invalid_argument&) { refused = true; }
            require(refused, "cannot reinterpret the original entry flag as a return");
        }
    }
}

CIRCUIT_TEST("End returns apply the saved spawn angle to velocity only on the newer release") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        for (bool glass : {false, true}) {
            Transit trial(game);
            const bool modern = trial.bundle.protocol == 772;
            const auto to_end = [](auto) { return destination; };
            trial.config.overworld_floor_y = -61;
            trial.config.overworld_spawn = glass ? BlockPos{18, -56, 9} : BlockPos{9, 91, 8};
            trial.config.overworld_spawn_angle = glass ? -90.f : 45.f;
            trial.open(trial.strict->dump());
            trial.advance(trial.admit({ticket(2, {}, 1)}, to_end));
            if (glass) {
                trial.advance(trial.admit({ticket(3, {1, 0}, 1)}));
                trial.advance(trial.admit({place({18, 33, 9}, blocks::glass())}));
            }
            const auto from = glass ? Vec3{0.25, 0., 0.125} : Vec3{0.125, 0.125, 0.25};
            const auto rot = glass ? ItemRotation{55.f, 14.f} : ItemRotation{25.f, 33.f};
            const SpawnItem item{{0.5, 64.5, 0.5}, from, {items::coal, 2}, 17, 84, true, true};
            auto pending = trial.advance(trial.admit({place(gate, registry_block("end_portal")), item}, to_end));
            const auto& before = only(pending, destination);
            pending.level(destination).entities.front().item().rotation = rot;
            trial.open(pending);
            const auto landed = trial.advance({});
            const auto& after = only(landed, surface);
            const auto v = glass ? Vec3{0.12250000238418582, 0., -0.24500000476837155}
                                 : Vec3{-0.08662058089877789, 0.1225, 0.25986174269633366};
            const auto yaw = glass ? -35.f : 70.f;
            require(after.position == (glass ? Vec3{18.5, 34., 9.5} : Vec3{9.5, -60., 8.5}) &&
                    after.velocity == (modern ? v : before.velocity) && after.item().rotation.pitch == rot.pitch &&
                    after.item().rotation.yaw == (modern ? yaw : rot.yaw), "return trajectory and pitch");
        }
    }
}

CIRCUIT_TEST("End returns ignore torches and leaves but land on water and preserve unwrapped yaw") {
    struct Landing {
        float yaw, heading;
        BlockState top;
        double y, vx, vz;
    };
    const auto leaf = registry_block("oak_leaves", {{"distance", "7"}, {"persistent", "true"}, {"waterlogged", "false"}});
    const Landing examples[] = {
        {295.f, 170.125f, registry_block("torch"), -23., -0.2623811491236374, -0.07865992833285773},
        {-270.f, -170.125f, registry_block("blue_carpet"), -23., -0.22035663214046863, -0.1627089622991953},
        {-64.f, -136.25f, leaf, -60., -0.09225508496905022, -0.2579151954780343},
        {129.f, 61.875f, blocks::water_source(), -22., 0.007462386187118142, 0.2738057390991422},
        {-3.25f, 11.9375f, blocks::air(), -64., 0.2143608153981189, 0.17052209031168708}
    };
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        for (const auto& example : examples) {
            Transit trial(game);
            const auto to_end = [](auto) { return destination; };
            trial.config.overworld_spawn = {3, 23, 7};
            trial.config.overworld_spawn_angle = example.heading;
            if (!example.top.is_air()) trial.config.overworld_floor_y = -61;
            trial.open(trial.strict->dump());
            trial.advance(trial.admit({ticket(2, {}, 1)}, to_end));
            trial.advance(trial.admit({ticket(3, {}, 1)}));
            const SpawnItem item{{0.5, 64.5, 0.5}, {0.25, 0., 0.125}, {items::coal, 2}, 17, 84, true, true};
            auto pending = trial.advance(trial.admit({place(gate, registry_block("end_portal")), item}, to_end));
            const auto& before = only(pending, destination);
            pending.level(destination).entities.front().item().rotation = {example.yaw, -14.f};
            trial.open(pending);
            const bool solid = example.top != leaf && !example.top.is_air();
            const auto landed = trial.advance(trial.admit({place({3, -24, 7}, solid ? blocks::stone() : blocks::air()),
                                                         place({3, -23, 7}, example.top)}));
            const auto& after = only(landed, surface);
            const bool modern = trial.bundle.protocol == 772;
            require(after.position == Vec3{3.5, example.y, 7.5}, "destination uses the highest motion blocker except foliage");
            require(after.item().rotation == ItemRotation{example.yaw + (modern ? example.heading : 0.f), -14.f},
                    "no modulo reduction after adding the world heading");
            require(after.velocity == (modern ? Vec3{example.vx, 0., example.vz} : before.velocity),
                    "preserve sampled trigonometric table entries at fractional headings");
        }
    }
}


constexpr auto lower = DimensionId::the_nether;
using Opening = circuit::gameplay::detail::NetherOpening;
constexpr Opening wide{{10, 75, 1}, Direction::south, 5, 6};
constexpr Opening small{{80, 72, 8}, Direction::east, 2, 3};

void ignite(Transit& world, DimensionId level, Opening frame, std::uint32_t id) {
    const auto where = [level](auto) { return level; };
    world.advance(world.admit({ticket(id, chunk_of(frame.origin), 1)}, where));
    std::vector<CommandBody> build;
    for (int u = -1; u <= frame.width; ++u)
        for (int v = -1; v <= frame.height; ++v)
            if (u < 0 || u == frame.width || v < 0 || v == frame.height)
                build.push_back(place(frame.origin.relative(frame.along, u).relative(Direction::up, v), blocks::obsidian()));
    build.push_back(place(frame.origin, registry_block("fire")));
    const auto state = world.advance(world.admit(std::move(build), where));
    require(state_at(state, frame.origin, level) == circuit::gameplay::detail::nether_portal(frame.along), "lit opening");
}

SpawnItem suspended(Vec3 pos, Vec3 velocity = {}) {
    return {pos, velocity, {items::coal, 2}, 17, 84, true, true};
}

CIRCUIT_TEST("a Nether gate preserves item identity and rekindles the cooldown in either dimension") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (bool outbound : {false, true}) {
        Transit trial(game);
        ignite(trial, lower, wide, 11);
        ignite(trial, surface, small, 12);
        const auto from = outbound ? surface : lower, to = outbound ? lower : surface;
        const auto spawn = outbound ? suspended({80.5, 72.75, 8.5}) : suspended({10.375, 77.75, 3.5});
        auto pending = trial.advance(trial.admit({spawn}, [from](auto) { return from; }));
        const auto& e = only(pending, from);
        require(e.item().portal.nether_entry == block_of(spawn.position) && e.item().age == 85, "first contact saved");
        pending.level(from).entities.front().item().rotation = {33.f, 14.f};
        trial.open(pending);
        const auto arrived = trial.advance({});
        const auto& next = only(arrived, to);
        require(arrived.level(from).entities.empty() && next.id == e.id && next.uuid == e.uuid &&
                next.item().rotation.yaw == 123.f && next.item().rotation.pitch == 14.f &&
                trial.strict->entity_occupied(e.uuid) && trial.oracle->entity_occupied(e.uuid), "move the existing item");
        require(next.item().age == (outbound ? 86 : 85) && next.item().pickup_delay == (outbound ? 15 : 16) &&
                next.item().portal == ItemPortalState{false, 300}, "only the later level runs the traveller");
        const auto expected = outbound ? Vec3{10.5, 76.56818181818181, 2.142857142857143} : Vec3{81., 73.31521739130434, 8.375};
        require(std::abs(next.position.x - expected.x) < 1.e-10 && std::abs(next.position.y - expected.y) < 1.e-10 &&
                std::abs(next.position.z - expected.z) < 1.e-10, "observed relative position");
        trial.open(arrived);
        const auto held = trial.advance({});
        require(only(held, to).item().portal == ItemPortalState{false, 300}, "continued overlap prevents a bounce");
    }
}

CIRCUIT_TEST("a saved portal is found without promoting all columns in the search square") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Transit trial(game);
        ignite(trial, lower, wide, 11);
        trial.advance(trial.admit({RemoveTicket{11}}, [](auto) { return lower; }));
        ignite(trial, surface, small, 12);
        const auto pending = trial.advance(trial.admit({suspended({81., 73.5, 9.1})}));
        const auto& old = pending.level(lower);
        require(std::ranges::all_of(old.chunks, [](const auto& c) { return c.level == ChunkLevel::unloaded; }),
                "only saved sections contain the destination");
        trial.open(pending);
        const auto arrived = trial.advance({});
        const auto& e = only(arrived, lower);
        require(e.position == Vec3{11.1, 78.13636363636364, 3.5} && e.item().rotation.yaw == 90.f &&
                arrived.level(lower).blocks == old.blocks, "reuse the wide Z opening even on an edge contact");
    }
}

CIRCUIT_TEST("two item arrivals share one new Nether gate and its four landing pads in the void") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Transit trial(game);
        ignite(trial, surface, small, 11);
        trial.advance(trial.admit({suspended({80.5, 72.75, 8.5}), suspended({81.5, 73.75, 8.75})}));
        const auto arrived = trial.advance({});
        const auto& l = arrived.level(lower);
        require(l.entities.size() == 2 && l.blocks.size() == 24 && l.entities[0].position == Vec3{9.5, 72.75, 1.5} &&
                l.entities[1].position == Vec3{10.5, 73.75, 1.75}, "one shared fallback opening");
        for (int x : {9, 10}) for (int z : {0, 2})
            require(state_at(arrived, {x, 71, z}, lower) == blocks::obsidian(), "support on both sides");
        require(std::ranges::count_if(arrived.tickets, [](const Ticket& t) {
            return t.type == TicketType::portal && t.dimension == lower;
        }) == 1, "a single portal ticket holds the landing");
    }
}

CIRCUIT_TEST("a moving return differentiates last-cell contact from departure contact on both releases") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        Transit trial(game);
        ignite(trial, lower, {{-10, 69, 5}, Direction::east, 3, 4}, 11);
        ignite(trial, surface, {{-80, 67, 40}, Direction::east, 4, 5}, 12);
        trial.advance(trial.admit({suspended({-8.5, 70., 5.5}, {0., 0.125, 0.375})}, [](auto) { return lower; }));
        const auto arrived = trial.advance({});
        const auto& e = only(arrived, surface);
        require(e.position == Vec3{-78., 68.425, 40.875} && e.item().portal.cooldown == 300 &&
                e.velocity == Vec3{0., 0.125 * 0.98, 0.375 * double(0.98f)}, "return keeps its post-drag motion");
        const auto after = trial.advance({});
        require(only(after, surface).item().portal.cooldown == (trial.bundle.protocol == 769 ? 299 : 300),
                "only the later release records the departure cell");
    }
}
} // namespace
