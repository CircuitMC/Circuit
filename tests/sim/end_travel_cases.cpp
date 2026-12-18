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

    explicit Transit(std::string_view game, std::string_view rules = portal_rules)
        : bundle(**BundleRegistry::select_for_replay(game, rules)) {
        WorldDump start;
        start.entity_namespace = circuit::entity::Uuid{179, 77};
        start.next_entity_id = 1;
        open(start);
    }
    void open(const WorldDump& state) {
        strict = rt::strict_engine_factory()(bundle, 41, {}, &state);
        oracle = circuit::oracle::oracle_engine_factory()(bundle, 41, {}, &state);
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
            const ItemPortalState expected = cooldown == 1 ? ItemPortalState{true, 0} : ItemPortalState{false, 300};
            require(observed.item().portal == expected, "positive cooldown blocks the crossing and refreshes");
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
} // namespace
