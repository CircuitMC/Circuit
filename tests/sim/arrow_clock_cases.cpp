// SPDX-License-Identifier: AGPL-3.0-only
#include "../oracle/oracle_engine.hpp"
#include "../support/check.hpp"
#include "../support/scenario.hpp"
#include <circuit/gameplay/items.hpp>
#include <circuit/runtime/strict.hpp>
#include <algorithm>

namespace {
using namespace circuit::test;
namespace rt = circuit::runtime;
constexpr auto dimension = DimensionId::overworld;

struct PotionRange {
    const VersionBundle& bundle;
    rt::EngineOptions options;
    std::unique_ptr<rt::Engine> strict, oracle;
    Admissions admit;

    explicit PotionRange(std::string_view game, bool tint_only = false) : bundle(**BundleRegistry::select_for_replay(game, portal_rules)) {
        auto data = std::make_shared<GameData>();
        data->arrow_effects_of = [tint_only](const ItemStack& stack) -> std::optional<GameData::ArrowEffects> {
            if (stack.item == items::tipped_arrow && !stack.components.empty()) {
                if (tint_only) return GameData::ArrowEffects{{}, 0};
                return GameData::ArrowEffects{{{0, {0, 450}}}, 0x33ebff};
            }
            return GameData::ArrowEffects{};
        };
        options.data = data;
        WorldDump seed;
        seed.entity_namespace = circuit::entity::Uuid{11, 79};
        seed.next_entity_id = 1;
        open(seed);
        step({ticket(2, {}, 1)});
    }

    void open(const WorldDump& state) {
        strict = rt::strict_engine_factory()(bundle, 41, options, &state);
        oracle = circuit::oracle::oracle_engine_factory()(bundle, 41, options, &state);
        require(strict->dump() == oracle->dump(), "same replay checkpoint");
    }

    WorldDump step(std::vector<CommandBody> commands = {}) {
        const auto list = admit(std::move(commands));
        strict->advance(list);
        oracle->advance(list);
        const auto now = strict->dump();
        require(now == oracle->dump() && strict->trace() == oracle->trace() && strict->events() == oracle->events() &&
                strict->changes() == oracle->changes() && strict->persistence() == oracle->persistence(),
                "arrow clock, events, recovery and dirty columns match");
        return now;
    }

    WorldDump embedded() {
        auto state = step({place({3, 64, 1}, blocks::stone())});
        auto& e = state.level(dimension).entities.emplace_back(EntityKind::arrow);
        e.assign_spawn_id({state.next_entity_id++});
        e.uuid = {7, e.id.value};
        e.position = {2.96, 64.5, 1.5};
        e.tick_count = 604;
        e.arrow().in_ground = true;
        e.arrow().life = 598;
        auto& shot = e.arrow().shot.emplace();
        shot.owner = {17, 20};
        shot.projectile = {items::tipped_arrow, 1, 0, ComponentPatch::make(bundle.protocol, {{0, {std::byte{10}, std::byte{0}}}}, {}, {})};
        return state;
    }

    void fade_event(bool expected) const {
        const auto events = strict->events();
        const auto found = std::ranges::find(events, TraceKind::arrow_faded, &TraceRecord::kind);
        require((found != events.end()) == expected, "the arrow fades on exactly the expected turn");
        if (expected)
            require(found->a == 1 && found->pos == BlockPos{2, 64, 1} && !found->b && !found->c &&
                    std::ranges::count(events, TraceKind::arrow_faded, &TraceRecord::kind) == 1, "one effect at the embedded arrow");
    }
};

CIRCUIT_TEST("a tipped arrow loses its complete potion stack at six hundred embedded turns") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        PotionRange range(game);
        range.open(range.embedded());
        auto state = range.step();
        const auto before = state.level(dimension).entities.at(0).arrow();
        require(before.life == 599 && before.shot->projectile.item == items::tipped_arrow, "flight does not age the potion");
        range.fade_event(false);
        range.open(state);
        state = range.step();
        const auto after = state.level(dimension).entities.at(0).arrow();
        require(after.life == 600 && after.in_ground && after.shot && after.shot->projectile == ItemStack{} &&
                after.shot->owner == before.shot->owner, "same entity and original lifetime, ordinary arrow pickup");
        range.fade_event(true);
        range.open(state);
        range.step();
        range.fade_event(false);
    }
}

CIRCUIT_TEST("server restart resets the tipped arrow clock without extending despawn or changing replay") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        PotionRange range(game);
        auto state = range.embedded();
        state.level(dimension).entities.at(0).arrow().life = 194;
        range.open(state);
        state = range.step({LevelsStarted{}});
        const auto& reloaded = state.level(dimension).entities.at(0);
        require(reloaded.tick_count == 1 && reloaded.arrow().life == 195 && !reloaded.arrow().shot->projectile.empty(),
                "a real start resets only loaded age");
        // Advance the two clocks together to either side of the boundary.
        auto& saved = state.level(dimension).entities.at(0);
        saved.tick_count = 598;
        saved.arrow().life = 792;
        range.open(state);
        state = range.step();
        require(state.level(dimension).entities.at(0).arrow().life == 793 &&
                !state.level(dimension).entities.at(0).arrow().shot->projectile.empty(), "599 turns since reloading");
        range.fade_event(false);
        range.open(state);
        state = range.step();
        require(state.level(dimension).entities.at(0).arrow().life == 794 &&
                state.level(dimension).entities.at(0).arrow().shot->projectile.empty(), "600 turns since reloading");
        range.fade_event(true);
        PotionRange expiry(game);
        state = expiry.embedded();
        state.level(dimension).entities.at(0).arrow().life = 1199;
        expiry.open(state);
        state = expiry.step({LevelsStarted{}});
        require(state.level(dimension).entities.empty(), "restarting cannot renew the arrow itself");
        expiry.fade_event(false);
    }
}

CIRCUIT_TEST("a restart delays fading only for colored ordinary arrows and keeps their embedded life") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (bool tinted : {false, true}) {
        PotionRange range(game);
        auto state = range.embedded();
        auto& arrow = state.level(dimension).entities.front().arrow();
        arrow.life = 599;
        arrow.shot->projectile.item = items::arrow;
        const auto ammo = arrow.shot->projectile;
        auto data = std::make_shared<GameData>();
        data->arrow_effects_of = [tinted](const ItemStack& stack) -> std::optional<GameData::ArrowEffects> {
            if (tinted && stack.item == items::arrow) return GameData::ArrowEffects{{}, 0};
            return GameData::ArrowEffects{};
        };
        range.options.data = data;
        range.open(state);
        state = range.step({LevelsStarted{}});
        auto& saved = state.level(dimension).entities.front();
        require(saved.tick_count == (tinted ? 1u : 605u) && saved.arrow().life == 600 &&
                saved.arrow().shot->projectile == ammo, "the restart preserves ammunition at the old deadline");
        range.fade_event(false);
        if (!tinted) continue;
        saved.tick_count = 599;
        saved.arrow().life = 1198;
        range.open(state);
        state = range.step();
        range.fade_event(true);
        require(state.level(dimension).entities.front().arrow().shot->projectile.empty(),
                "the new deadline survives a replay checkpoint");
        require(range.step().level(dimension).entities.empty(), "the arrow still expires at life 1200");
    }
}

CIRCUIT_TEST("a spectral arrow keeps its item through the potion clock boundary") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        PotionRange range(game);
        auto state = range.embedded();
        auto& e = state.level(dimension).entities.at(0);
        e.arrow().life = 599;
        e.arrow().shot->projectile = {items::spectral_arrow, 1};
        range.open(state);
        state = range.step({LevelsStarted{}});
        const auto& saved = state.level(dimension).entities.at(0);
        require(saved.tick_count == 605 && saved.arrow().life == 600 && saved.arrow().shot->projectile.item == items::spectral_arrow,
                "ordinary expiry does not affect a spectral arrow");
        range.fade_event(false);
    }
}

CIRCUIT_TEST("a skeleton's ordinary potion arrow loses the potion at life 600 and keeps the shooter and damage") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (bool potion : {false, true}) {
        PotionRange range(game);
        auto state = range.embedded();
        auto& e = state.level(dimension).entities.front();
        auto& shot = *e.arrow().shot;
        constexpr circuit::entity::Uuid mob{82, 911};
        shot.set_mob_owner(mob);
        shot.weapon = {items::bow, 1};
        shot.has_origin = shot.launched = shot.left_owner = true;
        shot.pickup_disabled = true;
        shot.last_impact = blocks::stone();
        shot.projectile.item = items::arrow;
        constexpr double damage = 2.0627759286389193;
        require(e.set_arrow_damage(damage), "rolled mob base damage");
        auto data = std::make_shared<GameData>();
        data->arrow_effects_of = [potion](const ItemStack& item) -> std::optional<GameData::ArrowEffects> {
            if (potion && item.item == items::arrow) return GameData::ArrowEffects{{{1, {0, 600}}}, 0x33ebff};
            return GameData::ArrowEffects{};
        };
        range.options.data = data;
        range.open(state);
        state = range.step();
        require(!state.level(dimension).entities.front().arrow().shot->projectile.empty(), "still present at 599");
        range.fade_event(false);
        range.open(state);
        state = range.step();
        const auto& current = state.level(dimension).entities.front();
        const auto& after = *current.arrow().shot;
        require(after.projectile.empty() == potion && after.mob_owner() == mob && after.pickup_disabled &&
                current.arrow_damage() == damage && current.arrow().life == 600, "only potion contents trigger fading");
        range.fade_event(potion);
    }
}

CIRCUIT_TEST("a colored tipped arrow fades even without a status effect but an empty arrow stays tipped") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) for (const bool colored : {false, true}) {
        PotionRange range(game, true);
        auto state = range.embedded();
        auto& e = state.level(dimension).entities.at(0);
        e.arrow().life = 599;
        e.arrow().shot->creative_only = true;
        if (!colored) e.arrow().shot->projectile.components = {};
        range.open(state);
        state = range.step();
        const auto& arrow = state.level(dimension).entities.at(0).arrow();
        const auto remaining = colored ? ItemStack{} : ItemStack{items::tipped_arrow, 1};
        require(arrow.shot && arrow.shot->creative_only && arrow.shot->projectile == remaining,
                "black is a real tint and losing the tint never grants pickup rights");
        range.fade_event(colored);
    }
}
CIRCUIT_TEST("only the actor keeps copied data when a tipped arrow fades and its pickup remains plain") {
    for (auto game : {"java-1.21.4", "java-1.21.8"}) {
        for (unsigned source : {0, 1, 2}) {
            PotionRange range(game);
            auto state = range.embedded();
            auto& e = state.level(dimension).entities.front();
            auto& shot = *e.arrow().shot;
            shot.has_origin = shot.launched = true;
            shot.last_impact = blocks::stone();
            const auto patch = ComponentPatch::make(range.bundle.protocol,
                {{0, {std::byte{10}, std::byte{1}, std::byte{}, std::byte{1}, std::byte{120}, std::byte{1}, std::byte{}}}},
                {}, {});
            shot.projectile.components = patch;
            if (source) {
                shot.owner = {};
                shot.ownerless = true;
                shot.copies_data = source == 1 && range.bundle.protocol == 772;
            } else shot.weapon = {items::bow, 1};
            const bool retained = range.bundle.protocol == 772 && source != 2;
            const auto id = e.id;
            require(e.set_projectile_tags(circuit::gameplay::EntityTags::make({"aged"}).value()), "ordered tag");
            range.open(state);
            state = range.step();
            require(state.level(dimension).entities.front().arrow_data().empty(), "the item is still the only source");
            range.open(state);
            state = range.step();
            range.fade_event(true);
            const auto& plain = state.level(dimension).entities.front();
            require(plain.arrow_data() == (retained ? patch : ComponentPatch{}) && plain.arrow().shot->projectile.empty() &&
                    !plain.arrow().shot->copies_data && plain.projectile_tags().values().size() == 1 &&
                    plain.projectile_tags().values().front() == "aged",
                    "only dispenser and player shots on the newer release retain separate data");
            range.open(state);
            constexpr PlayerKey collector{31, 78};
            state = range.step({PlayerPresence{collector, {2.25, 64., 1.5}}, PlayerMode{collector, 0},
                                PickUp{collector, id, hotbar_first, false}});
            require(state.level(dimension).entities.empty() &&
                    state.players.at(0).slots[hotbar_first] == ItemStack{items::arrow, 1},
                    "collect just one ordinary arrow after restoring");
        }
    }
}
} // namespace
